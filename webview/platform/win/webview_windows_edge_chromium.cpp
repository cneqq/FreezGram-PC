// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#include "webview/platform/win/webview_windows_edge_chromium.h"

#include "webview/webview_data_stream.h"
#include "webview/webview_embed.h"
#include "webview/platform/win/webview_windows_data_stream.h"
#include "base/algorithm.h"
#include "base/basic_types.h"
#include "base/event_filter.h"
#include "base/flat_map.h"
#include "base/flat_set.h"
#include "base/invoke_queued.h"
#include "base/options.h"
#include "base/timer.h"
#include "base/variant.h"
#include "base/unique_qptr.h"
#include "base/weak_ptr.h"
#include "base/platform/base_platform_info.h"
#include "base/platform/win/base_windows_co_task_mem.h"
#include "base/platform/win/base_windows_winrt.h"
#include "base/platform/win/wrl/wrl_implements_h.h"

#include <wrl/event.h>

#include <QtCore/QCryptographicHash>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonArray>
#include <QtCore/QMap>
#include <QtCore/QRegularExpression>
#include <QtCore/QUrlQuery>
#include <QtCore/QJsonObject>
#include <QtCore/QUrl>
#include <QtCore/QSet>
#include <QtGui/QDesktopServices>
#include <QtGui/QWindow>
#include <QtWidgets/QWidget>

#include <crl/crl_on_main.h>
#include <rpl/variable.h>

#include <memory>
#include <string>
#include <locale>
#include <utility>
#include <shlwapi.h>
#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>

namespace Webview::EdgeChromium {
namespace {

constexpr auto kKeepActiveInterval = crl::time(1000);
constexpr auto kSavedPermissionsTimeout = crl::time(1000);

constexpr auto kDataUrlPrefix
	= std::string_view("http://desktop-app-resource/");

[[nodiscard]] std::wstring ToWide(std::string_view string) {
	const auto length = MultiByteToWideChar(
		CP_UTF8,
		0,
		string.data(),
		string.size(),
		nullptr,
		0);
	auto result = std::wstring(length, wchar_t{});
	MultiByteToWideChar(
		CP_UTF8,
		0,
		string.data(),
		string.size(),
		result.data(),
		result.size());
	return result;
}

[[nodiscard]] std::string FromWide(std::wstring_view string) {
	const auto length = WideCharToMultiByte(
		CP_UTF8,
		0,
		string.data(),
		string.size(),
		nullptr,
		0,
		nullptr,
		nullptr);
	auto result = std::string(length, char{});
	WideCharToMultiByte(
		CP_UTF8,
		0,
		string.data(),
		string.size(),
		result.data(),
		result.size(),
		nullptr,
		nullptr);
	return result;
}

[[nodiscard]] std::string FromWide(const base::CoTaskMemString &string) {
	return string ? FromWide(string.data()) : std::string();
}

[[nodiscard]] bool AllowedRestrictedUrl(
		const std::string &value,
		const std::string &origin) {
	const auto url = QUrl(
		QString::fromStdString(value),
		QUrl::StrictMode);
	const auto expected = QUrl(
		QString::fromStdString(origin),
		QUrl::StrictMode);
	return url.isValid()
		&& expected.isValid()
		&& expected.scheme() == u"https"_q
		&& expected.userInfo().isEmpty()
		&& expected.port(443) == 443
		&& (url.scheme() == u"https"_q || url.scheme() == u"wss"_q)
		&& url.host() == expected.host()
		&& url.port(443) == 443
		&& url.userInfo().isEmpty();
}

HRESULT BlockRequest(
		ICoreWebView2Environment *environment,
		ICoreWebView2WebResourceRequestedEventArgs *args) {
	auto response = winrt::com_ptr<ICoreWebView2WebResourceResponse>();
	const auto result = environment->CreateWebResourceResponse(
		nullptr,
		403,
		L"Forbidden",
		L"Cache-Control: no-store",
		response.put());
	if (result != S_OK || !response) {
		return (result != S_OK) ? result : E_FAIL;
	}
	return args->put_Response(response.get());
}

void KeepProcessesActive(
		winrt::com_ptr<ICoreWebView2Environment> environment) {
	const auto processes = environment.try_as<ICoreWebView2Environment8>();
	auto infos = winrt::com_ptr<ICoreWebView2ProcessInfoCollection>();
	if (!processes || processes->GetProcessInfos(infos.put()) != S_OK) {
		return;
	}
	auto count = UINT();
	if (!infos || infos->get_Count(&count) != S_OK) {
		return;
	}
	for (auto i = UINT(); i != count; ++i) {
		auto info = winrt::com_ptr<ICoreWebView2ProcessInfo>();
		auto id = INT32();
		if (infos->GetValueAtIndex(i, info.put()) != S_OK
			|| !info
			|| info->get_ProcessId(&id) != S_OK
			|| id <= 0) {
			continue;
		}
		const auto process = OpenProcess(
			PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_INFORMATION,
			FALSE,
			id);
		if (process) {
			const auto guard = gsl::finally([&] { CloseHandle(process); });
			const auto priority = GetPriorityClass(process);
			if (priority == IDLE_PRIORITY_CLASS
				|| priority == BELOW_NORMAL_PRIORITY_CLASS) {
				SetPriorityClass(process, NORMAL_PRIORITY_CLASS);
			}
		}
	}
}

[[nodiscard]] bool CreateEngineFolder(const std::wstring &path) {
	const auto engine = path + L"\\EBWebView";
	if (!CreateDirectoryW(engine.c_str(), nullptr)
		&& GetLastError() != ERROR_ALREADY_EXISTS) {
		return false;
	}
	const auto attributes = GetFileAttributesW(engine.c_str());
	return (attributes != INVALID_FILE_ATTRIBUTES)
		&& (attributes & FILE_ATTRIBUTE_DIRECTORY)
		&& !(attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

[[nodiscard]] winrt::file_handle PinDirectory(const std::wstring &path) {
	auto result = winrt::file_handle(CreateFileW(
		path.c_str(),
		FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
		FILE_SHARE_READ | FILE_SHARE_WRITE,
		nullptr,
		OPEN_EXISTING,
		FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
		nullptr));
	auto info = FILE_BASIC_INFO();
	if (!result
		|| !GetFileInformationByHandleEx(
			result.get(),
			FileBasicInfo,
			&info,
			sizeof(info))
		|| !(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY)
		|| (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
		return {};
	}
	return result;
}

struct PendingPermission {
	winrt::com_ptr<ICoreWebView2PermissionRequestedEventArgs3> args;
	winrt::com_ptr<ICoreWebView2Deferral> deferral;
	std::string origin;
	COREWEBVIEW2_PERMISSION_KIND kind
		= COREWEBVIEW2_PERMISSION_KIND_UNKNOWN_PERMISSION;
};

class Handler
	: public winrt::implements<
		Handler,
		ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
		ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
		ICoreWebView2WebMessageReceivedEventHandler,
		ICoreWebView2PermissionRequestedEventHandler,
		ICoreWebView2NavigationStartingEventHandler,
		ICoreWebView2NavigationCompletedEventHandler,
		ICoreWebView2ContentLoadingEventHandler,
		ICoreWebView2DocumentTitleChangedEventHandler,
		ICoreWebView2SourceChangedEventHandler,
		ICoreWebView2NewWindowRequestedEventHandler,
		ICoreWebView2ScriptDialogOpeningEventHandler,
		ICoreWebView2WebResourceRequestedEventHandler,
		ICoreWebView2DownloadStartingEventHandler,
		ICoreWebView2BasicAuthenticationRequestedEventHandler,
		ICoreWebView2ClientCertificateRequestedEventHandler,
		ICoreWebView2ProcessFailedEventHandler,
		ICoreWebView2ZoomFactorChangedEventHandler>
	, public ZoomController
	, public base::has_weak_ptr {

public:
	Handler(
		Config config,
		HWND handle,
		winrt::file_handle userDataPin,
		std::function<void(not_null<Handler*>)> saveThis,
		std::function<void()> readyHandler);
	~Handler();

	const winrt::com_ptr<ICoreWebView2Environment> &environment() const {
		return _environment;
	}
	const winrt::com_ptr<ICoreWebView2Controller> &controller() const {
		return _controller;
	}
	const winrt::com_ptr<ICoreWebView2> &webview() const {
		return _webview;
	}
	[[nodiscard]] bool valid() const {
		return _window && _environment && _controller && _webview;
	}

	// Set by ~Instance before it closes the controller. The WebView2
	// runtime keeps its own reference to this handler, so it may well
	// outlive the Instance, and a callback that is still on the stack
	// must not touch the runtime objects after that point.
	void setDestroying() {
		_destroying = true;
	}

	void setOpaqueBg(QColor opaqueBg);

	HRESULT STDMETHODCALLTYPE Invoke(
		HRESULT res,
		ICoreWebView2Environment *env) override;
	HRESULT STDMETHODCALLTYPE Invoke(
		HRESULT res,
		ICoreWebView2Controller *controller) override;
	HRESULT STDMETHODCALLTYPE Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2WebMessageReceivedEventArgs *args) override;
	HRESULT STDMETHODCALLTYPE Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2PermissionRequestedEventArgs *args) override;
	HRESULT STDMETHODCALLTYPE Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2NavigationStartingEventArgs *args) override;
	HRESULT STDMETHODCALLTYPE Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2NavigationCompletedEventArgs *args) override;
	HRESULT STDMETHODCALLTYPE Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2ContentLoadingEventArgs *args) override;
	HRESULT STDMETHODCALLTYPE Invoke(
		ICoreWebView2 *sender,
		IUnknown *args) override;
	HRESULT STDMETHODCALLTYPE Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2SourceChangedEventArgs *args) override;
	HRESULT STDMETHODCALLTYPE Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2NewWindowRequestedEventArgs *args) override;
	HRESULT STDMETHODCALLTYPE Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2ScriptDialogOpeningEventArgs *args) override;
	HRESULT STDMETHODCALLTYPE Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2WebResourceRequestedEventArgs *args) override;
	HRESULT STDMETHODCALLTYPE Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2DownloadStartingEventArgs *args) override;
	HRESULT STDMETHODCALLTYPE Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2BasicAuthenticationRequestedEventArgs *args) override;
	HRESULT STDMETHODCALLTYPE Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2ClientCertificateRequestedEventArgs *args) override;
	HRESULT STDMETHODCALLTYPE Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2ProcessFailedEventArgs *args) override;
	HRESULT STDMETHODCALLTYPE Invoke(
		ICoreWebView2Controller *sender,
		IUnknown *args) override;

	rpl::producer<int> zoomValue() override {
		return _zoomValue.value();
	}
	void setZoom(int zoom) {
		if (_controller) {
			_controller->put_ZoomFactor(zoom / 100.);
		}
	}

	rpl::producer<NavigationHistoryState> navigationHistoryState() {
		return _navigationHistoryState.value();
	}

	[[nodiscard]] ZoomController *zoomController() {
		return this;
	}

private:
	void updateHistoryStates();
	void fireReady();
	[[nodiscard]] bool resetSavedPermissions();
	void savedPermissionsListed(
		const winrt::com_ptr<ICoreWebView2Profile4> &profile,
		HRESULT result,
		ICoreWebView2PermissionSettingCollectionView *list);
	void savedPermissionReset();
	void denyPermission(ICoreWebView2PermissionRequestedEventArgs *args);
	void requestPermission(
		ICoreWebView2PermissionRequestedEventArgs *args,
		COREWEBVIEW2_PERMISSION_KIND kind);
	void processPermissionRequests();

	// Keeps the folder unclaimable until every runtime object below is gone.
	winrt::file_handle _userDataPin;
	HWND _window = nullptr;
	winrt::com_ptr<ICoreWebView2Environment> _environment;
	winrt::com_ptr<ICoreWebView2Controller> _controller;
	winrt::com_ptr<ICoreWebView2> _webview;
	std::function<void(Webview::Message)> _messageHandler;
	std::function<bool(std::string, bool)> _navigationPolicyHandler;
	std::function<void()> _navigationStartHandler;
	std::function<void(bool)> _navigationDoneHandler;
	std::function<DialogResult(DialogArgs)> _dialogHandler;
	PermissionHandler _permissionHandler;
	std::function<DataResult(DataRequest)> _dataRequestHandler;
	std::function<void()> _readyHandler;
	base::flat_map<
		winrt::com_ptr<ICoreWebView2WebResourceRequestedEventArgs>,
		winrt::com_ptr<ICoreWebView2Deferral>> _pending;
	std::vector<PendingPermission> _permissionRequests;
	base::flat_set<std::pair<
		std::string,
		COREWEBVIEW2_PERMISSION_KIND>> _allowedPermissions;

	rpl::variable<NavigationHistoryState> _navigationHistoryState;
	rpl::variable<int> _zoomValue;

	QColor _opaqueBg;
	std::string _restrictedOrigin;
	bool _debug = false;
	bool _destroying = false;
	bool _permissionAsking = false;

	base::Timer _savedPermissionsTimer;
	int _savedPermissionsPending = 0;

};

Handler::Handler(
	Config config,
	HWND handle,
	winrt::file_handle userDataPin,
	std::function<void(not_null<Handler*>)> saveThis,
	std::function<void()> readyHandler)
: _userDataPin(std::move(userDataPin))
, _window(handle)
, _messageHandler(std::move(config.messageHandler))
, _navigationPolicyHandler(std::move(config.navigationPolicyHandler))
, _navigationStartHandler(std::move(config.navigationStartHandler))
, _navigationDoneHandler(std::move(config.navigationDoneHandler))
, _dialogHandler(std::move(config.dialogHandler))
, _permissionHandler(std::move(config.permissionHandler))
, _dataRequestHandler(std::move(config.dataRequestHandler))
, _readyHandler(std::move(readyHandler))
, _opaqueBg(config.opaqueBg)
, _restrictedOrigin(std::move(config.restrictedOrigin))
, _debug(config.debug)
, _savedPermissionsTimer([=] { fireReady(); }) {
	saveThis(this);
	setOpaqueBg(_opaqueBg);
}

Handler::~Handler() = default;

void Handler::setOpaqueBg(QColor opaqueBg) {
	_opaqueBg = Platform::IsWindows10OrGreater()
		? QColor(255, 255, 255, 0)
		: opaqueBg;
	if (const auto late = _controller.try_as<ICoreWebView2Controller2>()) {
		late->put_DefaultBackgroundColor({
			uchar(_opaqueBg.alpha()),
			uchar(_opaqueBg.red()),
			uchar(_opaqueBg.green()),
			uchar(_opaqueBg.blue())
		});
	}
}

HRESULT STDMETHODCALLTYPE Handler::Invoke(
		HRESULT res,
		ICoreWebView2Environment *env) {
	if (_destroying) {
		return S_OK;
	}
	_environment.copy_from(env);
	if (!_environment) {
		return E_FAIL;
	}
	if (!_restrictedOrigin.empty()) {
		const auto advanced = _environment.try_as<ICoreWebView2Environment10>();
		if (!advanced) {
			return E_NOINTERFACE;
		}
		auto options = winrt::com_ptr<ICoreWebView2ControllerOptions>();
		auto result = advanced->CreateCoreWebView2ControllerOptions(
			options.put());
		if (result != S_OK || !options) {
			return E_FAIL;
		}
		result = options->put_IsInPrivateModeEnabled(TRUE);
		return (result == S_OK)
			? advanced->CreateCoreWebView2ControllerWithOptions(
				_window,
				options.get(),
				this)
			: result;
	}
	_environment->CreateCoreWebView2Controller(_window, this);
	return S_OK;
}

HRESULT STDMETHODCALLTYPE Handler::Invoke(
		HRESULT res,
		ICoreWebView2Controller *controller) {
	if (_destroying) {
		if (controller) {
			controller->Close();
		}
		return S_OK;
	} else if (!_readyHandler) {
		return S_OK;
	}
	_controller.copy_from(controller);
	auto waiting = false;
	const auto guard = gsl::finally([&] {
		if (!waiting) {
			fireReady();
		}
	});
	if (!_controller) {
		_window = nullptr;
		return E_FAIL;
	}

	_controller->get_CoreWebView2(_webview.put());
	if (!_webview) {
		return E_FAIL;
	}
	auto token = ::EventRegistrationToken();
	_webview->add_WebMessageReceived(this, &token);
	if (_webview->add_PermissionRequested(this, &token) != S_OK) {
		_controller->Close();
		_window = nullptr;
		return E_FAIL;
	}
	_webview->add_NavigationStarting(this, &token);
	_webview->add_NavigationCompleted(this, &token);
	_webview->add_ContentLoading(this, &token);
	_webview->add_DocumentTitleChanged(this, &token);
	_webview->add_SourceChanged(this, &token);
	_webview->add_NewWindowRequested(this, &token);
	_webview->add_ScriptDialogOpening(this, &token);
	_webview->add_WebResourceRequested(this, &token);
	const auto downloads = _webview.try_as<ICoreWebView2_4>();
	const auto downloadsBlocked = downloads
		&& (downloads->add_DownloadStarting(this, &token) == S_OK);
	if (!_restrictedOrigin.empty()) {
		if (!downloadsBlocked) {
			return E_NOINTERFACE;
		}
		const auto authentication = _webview.try_as<ICoreWebView2_10>();
		const auto certificates = _webview.try_as<ICoreWebView2_5>();
		if (!authentication || !certificates) {
			return E_NOINTERFACE;
		}
		auto result = authentication->add_BasicAuthenticationRequested(
			this,
			&token);
		if (result != S_OK) {
			return result;
		}
		result = certificates->add_ClientCertificateRequested(this, &token);
		if (result != S_OK) {
			return result;
		}
		result = _webview->add_ProcessFailed(this, &token);
		if (result != S_OK) {
			return result;
		}
	}

	_controller->add_ZoomFactorChanged(this, &token);

	const auto filter = _restrictedOrigin.empty()
		? (ToWide(kDataUrlPrefix) + L'*')
		: L"*";
	auto hr = _webview->AddWebResourceRequestedFilter(
		filter.c_str(),
		COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
	if (hr != S_OK) {
		return E_FAIL;
	}

	auto settings = winrt::com_ptr<ICoreWebView2Settings>();
	hr = _webview->get_Settings(settings.put());
	if (hr != S_OK || !settings) {
		return E_FAIL;
	}
	settings->put_AreDefaultContextMenusEnabled(
		_debug && _restrictedOrigin.empty());
	settings->put_AreDevToolsEnabled(_debug && _restrictedOrigin.empty());
	settings->put_AreDefaultScriptDialogsEnabled(FALSE);
	settings->put_IsStatusBarEnabled(FALSE);
	if (!_restrictedOrigin.empty()) {
		const auto reputation = settings.try_as<ICoreWebView2Settings8>();
		if (!reputation) {
			return E_NOINTERFACE;
		}
		const auto reputationResult
			= reputation->put_IsReputationCheckingRequired(FALSE);
		if (reputationResult != S_OK) {
			return reputationResult;
		}
		const auto advanced = _webview.try_as<ICoreWebView2_8>();
		if (!advanced) {
			return E_NOINTERFACE;
		}
		const auto result = advanced->put_IsMuted(TRUE);
		if (result != S_OK) {
			return result;
		}
	}

	setOpaqueBg(_opaqueBg);

	// WHY: answers to WebView2's own prompts stay saved in the profile.
	waiting = _restrictedOrigin.empty() && resetSavedPermissions();
	return S_OK;
}

void Handler::fireReady() {
	_savedPermissionsTimer.cancel();
	if (_destroying) {
		return;
	} else if (const auto onstack = base::take(_readyHandler)) {
		onstack();
	}
}

bool Handler::resetSavedPermissions() {
	const auto modern = _webview.try_as<ICoreWebView2_13>();
	auto profile = winrt::com_ptr<ICoreWebView2Profile>();
	if (!modern || modern->get_Profile(profile.put()) != S_OK || !profile) {
		return false;
	}
	const auto saved = profile.try_as<ICoreWebView2Profile4>();
	if (!saved) {
		return false;
	}
	const auto weak = base::make_weak(this);
	_savedPermissionsTimer.callOnce(kSavedPermissionsTimeout);
	const auto started = saved->GetNonDefaultPermissionSettings(
		Microsoft::WRL::Callback<
			ICoreWebView2GetNonDefaultPermissionSettingsCompletedHandler>(
			[weak, saved](
					HRESULT result,
					ICoreWebView2PermissionSettingCollectionView *list
					) -> HRESULT {
				if (const auto that = weak.get()) {
					that->savedPermissionsListed(saved, result, list);
				}
				return S_OK;
			}).Get());
	if (started != S_OK) {
		_savedPermissionsTimer.cancel();
		return false;
	}
	return true;
}

void Handler::savedPermissionsListed(
		const winrt::com_ptr<ICoreWebView2Profile4> &profile,
		HRESULT result,
		ICoreWebView2PermissionSettingCollectionView *list) {
	if (_destroying) {
		return;
	}
	// Held until every entry is asked for: a completion may come at once.
	++_savedPermissionsPending;
	auto count = UINT32();
	if (result == S_OK && list && list->get_Count(&count) == S_OK) {
		const auto weak = base::make_weak(this);
		for (auto i = UINT32(); i != count; ++i) {
			auto setting = winrt::com_ptr<ICoreWebView2PermissionSetting>();
			auto kind = COREWEBVIEW2_PERMISSION_KIND{};
			auto origin = base::CoTaskMemString();
			if (list->GetValueAtIndex(i, setting.put()) != S_OK
				|| !setting
				|| setting->get_PermissionKind(&kind) != S_OK
				|| kind == COREWEBVIEW2_PERMISSION_KIND_AUTOPLAY
				|| setting->get_PermissionOrigin(origin.put()) != S_OK
				|| !origin) {
				continue;
			}
			++_savedPermissionsPending;
			const auto started = profile->SetPermissionState(
				kind,
				origin.data(),
				COREWEBVIEW2_PERMISSION_STATE_DEFAULT,
				Microsoft::WRL::Callback<
					ICoreWebView2SetPermissionStateCompletedHandler>(
					[weak](HRESULT) -> HRESULT {
						if (const auto that = weak.get()) {
							that->savedPermissionReset();
						}
						return S_OK;
					}).Get());
			if (started != S_OK) {
				--_savedPermissionsPending;
			}
		}
	}
	savedPermissionReset();
}

void Handler::savedPermissionReset() {
	if (_savedPermissionsPending > 0 && !--_savedPermissionsPending) {
		fireReady();
	}
}

HRESULT STDMETHODCALLTYPE Handler::Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2WebMessageReceivedEventArgs *args) {
	auto sourceUrl = base::CoTaskMemString();
	args->get_Source(sourceUrl.put());
	auto mainUrl = base::CoTaskMemString();
	sender->get_Source(mainUrl.put());
	if (!sourceUrl
		|| !mainUrl
		|| std::wstring_view(sourceUrl.data()) != mainUrl.data()) {
		return S_OK;
	}

	auto message = base::CoTaskMemString();
	const auto result = args->TryGetWebMessageAsString(message.put());

	if (result == S_OK && message) {
		const auto messageText = FromWide(message);
		const auto sourceText = FromWide(sourceUrl);
		const auto weak = base::make_weak(this);
		_messageHandler(Webview::Message{
			.text = messageText,
			.sourceUrl = sourceText,
		});
		if (!weak || _destroying) {
			// The handler destroyed the webview, so `sender` and the rest
			// of the object graph below this callback are already gone.
			return S_OK;
		}
		if (_restrictedOrigin.empty()) {
			sender->PostWebMessageAsString(message.data());
		}
	}
	return S_OK;
}

HRESULT STDMETHODCALLTYPE Handler::Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2PermissionRequestedEventArgs *args) {
	auto kind = COREWEBVIEW2_PERMISSION_KIND{};
	const auto result = args->get_PermissionKind(&kind);
	if (result == S_OK) {
		if (!_restrictedOrigin.empty()) {
			denyPermission(args);
		} else if (kind == COREWEBVIEW2_PERMISSION_KIND_CLIPBOARD_READ) {
			// Never let the page read the clipboard on its own, not even
			// after asking the user: navigator.clipboard.read/readText()
			// would give any embedded content silent access to whatever
			// the user copied. The embedder is expected to expose its own
			// method for that, gated on a real user interaction.
			denyPermission(args);
		} else if (kind == COREWEBVIEW2_PERMISSION_KIND_MICROPHONE
			|| kind == COREWEBVIEW2_PERMISSION_KIND_CAMERA
			|| kind == COREWEBVIEW2_PERMISSION_KIND_GEOLOCATION) {
			requestPermission(args, kind);
		} else if (kind != COREWEBVIEW2_PERMISSION_KIND_AUTOPLAY) {
			// WHY: the default state has WebView2 ask and remember itself.
			denyPermission(args);
		}
	} else {
		denyPermission(args);
	}
	return S_OK;
}

HRESULT STDMETHODCALLTYPE Handler::Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2NavigationStartingEventArgs *args) {
	auto uri = base::CoTaskMemString();
	const auto result = args->get_Uri(uri.put());

	if (result == S_OK && uri && _navigationPolicyHandler) {
		const auto weak = base::make_weak(this);
		const auto allowed = _navigationPolicyHandler(FromWide(uri), false);
		if (!weak || _destroying) {
			return S_OK;
		} else if (!allowed) {
			args->put_Cancel(TRUE);
			return S_OK;
		}
	}
	if (_navigationStartHandler) {
		_navigationStartHandler();
	}
	updateHistoryStates();
	return S_OK;
}

HRESULT STDMETHODCALLTYPE Handler::Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2NavigationCompletedEventArgs *args) {
	auto isSuccess = BOOL(FALSE);
	const auto result = args->get_IsSuccess(&isSuccess);

	if (_navigationDoneHandler) {
		_navigationDoneHandler(result == S_OK && isSuccess);
	}
	updateHistoryStates();
	return S_OK;
}

HRESULT STDMETHODCALLTYPE Handler::Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2ContentLoadingEventArgs *args) {
	updateHistoryStates();
	return S_OK;
}

HRESULT STDMETHODCALLTYPE Handler::Invoke(
		ICoreWebView2 *sender,
		IUnknown *args) {
	updateHistoryStates();
	return S_OK;
}

HRESULT STDMETHODCALLTYPE Handler::Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2SourceChangedEventArgs *args) {
	updateHistoryStates();
	return S_OK;
}

HRESULT STDMETHODCALLTYPE Handler::Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2NewWindowRequestedEventArgs *args) {
	auto uri = base::CoTaskMemString();
	const auto result = args->get_Uri(uri.put());
	auto isUserInitiated = BOOL{};
	args->get_IsUserInitiated(&isUserInitiated);
	args->put_Handled(TRUE);

	if (result == S_OK && uri && isUserInitiated && _restrictedOrigin.empty()) {
		const auto url = FromWide(uri);
		if (_navigationPolicyHandler && _navigationPolicyHandler(url, true)) {
			QDesktopServices::openUrl(QString::fromStdString(url));
		}
	}
	return S_OK;
}

HRESULT STDMETHODCALLTYPE Handler::Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2ScriptDialogOpeningEventArgs *args) {
	auto kind = COREWEBVIEW2_SCRIPT_DIALOG_KIND_ALERT;
	auto hr = args->get_Kind(&kind);
	if (hr != S_OK) {
		return S_OK;
	}

	auto uri = base::CoTaskMemString();
	auto text = base::CoTaskMemString();
	auto value = base::CoTaskMemString();
	hr = args->get_Uri(uri.put());
	if (hr != S_OK || !uri) {
		return S_OK;
	}
	hr = args->get_Message(text.put());
	if (hr != S_OK || !text) {
		return S_OK;
	}
	hr = args->get_DefaultText(value.put());
	if (hr != S_OK || !value) {
		return S_OK;
	}

	const auto type = [&] {
		switch (kind) {
		case COREWEBVIEW2_SCRIPT_DIALOG_KIND_ALERT:
			return DialogType::Alert;
		case COREWEBVIEW2_SCRIPT_DIALOG_KIND_CONFIRM:
			return DialogType::Confirm;
		case COREWEBVIEW2_SCRIPT_DIALOG_KIND_PROMPT:
			return DialogType::Prompt;
		}
		return DialogType::Alert;
	}();
	// The handler may spin a nested event loop, and anything running in it
	// may destroy the webview together with this handler.
	const auto weak = base::make_weak(this);
	const auto result = _dialogHandler(DialogArgs{
		.type = type,
		.value = FromWide(value),
		.text = FromWide(text),
		.url = FromWide(uri),
	});
	if (!weak || _destroying) {
		return S_OK;
	}

	if (result.accepted) {
		args->Accept();
		if (kind == COREWEBVIEW2_SCRIPT_DIALOG_KIND_PROMPT) {
			const auto wide = ToWide(result.text);
			args->put_ResultText(wide.c_str());
		}
	}
	return S_OK;
}

HRESULT STDMETHODCALLTYPE Handler::Invoke(
		ICoreWebView2Controller *sender,
		IUnknown *args) {
	auto zoom = float64(0);
	sender->get_ZoomFactor(&zoom);
	_zoomValue = zoom * 100;
	return S_OK;
}

HRESULT STDMETHODCALLTYPE Handler::Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2WebResourceRequestedEventArgs *args) {
	auto request = winrt::com_ptr<ICoreWebView2WebResourceRequest>();
	auto hr = args->get_Request(request.put());
	if (hr != S_OK || !request) {
		return S_OK;
	}
	auto uri = base::CoTaskMemString();
	hr = request->get_Uri(uri.put());
	if (hr != S_OK || !uri) {
		return S_OK;
	}
	const auto ansi = FromWide(uri);
	if (!_restrictedOrigin.empty()
		&& !AllowedRestrictedUrl(ansi, _restrictedOrigin)) {
		return BlockRequest(_environment.get(), args);
	}
	auto headers = winrt::com_ptr<ICoreWebView2HttpRequestHeaders>();
	hr = request->get_Headers(headers.put());
	if (hr != S_OK || !headers) {
		return S_OK;
	}
	if (!_restrictedOrigin.empty()) {
		headers->RemoveHeader(L"Cookie");
	}
	winrt::com_ptr<ICoreWebView2HttpHeadersCollectionIterator> iterator;
	hr = headers->GetIterator(iterator.put());
	if (hr != S_OK || !iterator) {
		return S_OK;
	}
	const auto prefix = kDataUrlPrefix.size();
	if (ansi.size() <= prefix || ansi.compare(0, prefix, kDataUrlPrefix)) {
		return S_OK;
	}

	constexpr auto fail = [](
			ICoreWebView2Environment *environment,
			ICoreWebView2WebResourceRequestedEventArgs *args) {
		auto response = winrt::com_ptr<ICoreWebView2WebResourceResponse>();
		auto hr = environment->CreateWebResourceResponse(
			nullptr,
			404,
			L"Not Found",
			L"",
			response.put());
		if (hr == S_OK && response) {
			args->put_Response(response.get());
		}
		return S_OK;
	};
	constexpr auto done = [](
			ICoreWebView2Environment *environment,
			ICoreWebView2WebResourceRequestedEventArgs *args,
			DataResponse resolved) {
		auto &stream = resolved.stream;
		if (!stream) {
			return fail(environment, args);
		}
		const auto length = stream->size();
		const auto offset = resolved.streamOffset;
		const auto total = resolved.totalSize ? resolved.totalSize : length;
		const auto partial = (offset > 0) || (total != length);
		auto headers = L""
			L"Content-Type: " + ToWide(stream->mime()) +
			L"\nAccess-Control-Allow-Origin: *"
			L"\nAccept-Ranges: bytes"
			L"\nCache-Control: no-store"
			L"\nContent-Length: " + std::to_wstring(length);
		if (partial) {
			headers += L"\nContent-Range: bytes "
				+ std::to_wstring(offset)
				+ L'-'
				+ std::to_wstring(offset + length - 1)
				+ L'/'
				+ std::to_wstring(total);
		}
		auto response = winrt::com_ptr<ICoreWebView2WebResourceResponse>();
		auto hr = environment->CreateWebResourceResponse(
			Microsoft::WRL::Make<DataStreamCOM>(std::move(stream)).Detach(),
			partial ? 206 : 200,
			partial ? L"Partial Content" : L"OK",
			headers.c_str(),
			response.put());
		if (hr == S_OK && response) {
			args->put_Response(response.get());
		}
		return S_OK;
	};
	const auto callback = crl::guard(this, [=](DataResponse response) {
		done(_environment.get(), args, std::move(response));
		auto copy = winrt::com_ptr<ICoreWebView2WebResourceRequestedEventArgs>();
		copy.copy_from(args);
		if (const auto deferral = _pending.take(copy)) {
			(*deferral)->Complete();
		}
	});
	auto prepared = DataRequest{
		.id = ansi.substr(prefix),
		.done = std::move(callback),
	};
	while (true) {
		auto hasCurrent = BOOL();
		hr = iterator->get_HasCurrentHeader(&hasCurrent);
		if (hr != S_OK || !hasCurrent) {
			break;
		}
		auto name = base::CoTaskMemString();
		auto value = base::CoTaskMemString();
		hr = iterator->GetCurrentHeader(name.put(), value.put());
		if (hr != S_OK || !name || !value) {
			break;
		} else if (FromWide(name) == "Range") {
			const auto data = FromWide(value);
			ParseRangeHeaderFor(prepared, FromWide(value));
		}
		auto hasNext = BOOL();
		hr = iterator->MoveNext(&hasNext);
		if (hr != S_OK || !hasNext) {
			break;
		}
	}

	const auto result = _dataRequestHandler
		? _dataRequestHandler(prepared)
		: DataResult::Failed;
	if (result == DataResult::Failed) {
		return fail(_environment.get(), args);
	} else if (result == DataResult::Pending) {
		auto deferral = winrt::com_ptr<ICoreWebView2Deferral>();
		hr = args->GetDeferral(deferral.put());
		if (hr != S_OK || !deferral) {
			return fail(_environment.get(), args);
		}
		auto copy = winrt::com_ptr<ICoreWebView2WebResourceRequestedEventArgs>();
		copy.copy_from(args);
		_pending.emplace(std::move(copy), std::move(deferral));
	}
	return S_OK;
}

HRESULT STDMETHODCALLTYPE Handler::Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2DownloadStartingEventArgs *args) {
	args->put_Cancel(TRUE);
	args->put_Handled(TRUE);
	return S_OK;
}

HRESULT STDMETHODCALLTYPE Handler::Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2BasicAuthenticationRequestedEventArgs *args) {
	if (!_restrictedOrigin.empty()) {
		args->put_Cancel(TRUE);
	}
	return S_OK;
}

HRESULT STDMETHODCALLTYPE Handler::Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2ClientCertificateRequestedEventArgs *args) {
	if (!_restrictedOrigin.empty()) {
		args->put_Cancel(TRUE);
		args->put_Handled(TRUE);
	}
	return S_OK;
}

HRESULT STDMETHODCALLTYPE Handler::Invoke(
		ICoreWebView2 *sender,
		ICoreWebView2ProcessFailedEventArgs *args) {
	if (!_restrictedOrigin.empty() && _navigationDoneHandler) {
		_navigationDoneHandler(false);
	}
	return S_OK;
}

void Handler::updateHistoryStates() {
	if (!_webview) {
		return;
	};
	auto canGoBack = BOOL(FALSE);
	auto canGoForward = BOOL(FALSE);
	auto url = base::CoTaskMemString();
	auto title = base::CoTaskMemString();
	_webview->get_CanGoBack(&canGoBack);
	_webview->get_CanGoForward(&canGoForward);
	_webview->get_Source(url.put());
	_webview->get_DocumentTitle(title.put());
	_navigationHistoryState = NavigationHistoryState{
		.url = FromWide(url),
		.title = FromWide(title),
		.canGoBack = (canGoBack == TRUE),
		.canGoForward = (canGoForward == TRUE),
	};
}

void Handler::denyPermission(
		ICoreWebView2PermissionRequestedEventArgs *args) {
	auto owned = winrt::com_ptr<ICoreWebView2PermissionRequestedEventArgs>();
	owned.copy_from(args);
	const auto transient
		= owned.try_as<ICoreWebView2PermissionRequestedEventArgs3>();
	if (transient) {
		transient->put_SavesInProfile(FALSE);
	}
	args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
}

void Handler::requestPermission(
		ICoreWebView2PermissionRequestedEventArgs *args,
		COREWEBVIEW2_PERMISSION_KIND kind) {
	if (_destroying) {
		return;
	}
	auto owned = winrt::com_ptr<ICoreWebView2PermissionRequestedEventArgs>();
	owned.copy_from(args);
	const auto transient
		= owned.try_as<ICoreWebView2PermissionRequestedEventArgs3>();
	// WHY: the profile is shared with other web views and outlives this
	// one, so nothing may be saved there; DENY holds until the user allows.
	if (!transient
		|| transient->put_SavesInProfile(FALSE) != S_OK
		|| transient->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY) != S_OK) {
		return;
	}
	auto uri = base::CoTaskMemString();
	if (!_permissionHandler
		|| transient->get_Uri(uri.put()) != S_OK
		|| !uri) {
		return;
	}
	const auto url = QUrl(
		QString::fromStdString(FromWide(uri)),
		QUrl::StrictMode);
	const auto scheme = url.scheme();
	const auto secure = (scheme == u"https"_q);
	if (!url.isValid()
		|| (!secure && scheme != u"http"_q)
		|| url.host().isEmpty()) {
		return;
	}
	const auto origin = scheme.toStdString()
		+ "://"
		+ url.host().toStdString()
		+ ':'
		+ std::to_string(url.port(secure ? 443 : 80));
	if (_allowedPermissions.contains(std::pair(origin, kind))) {
		transient->put_State(COREWEBVIEW2_PERMISSION_STATE_ALLOW);
		return;
	}
	auto deferral = winrt::com_ptr<ICoreWebView2Deferral>();
	if (transient->GetDeferral(deferral.put()) != S_OK || !deferral) {
		return;
	}
	_permissionRequests.push_back({
		.args = transient,
		.deferral = std::move(deferral),
		.origin = origin,
		.kind = kind,
	});
	crl::on_main(this, [=] {
		processPermissionRequests();
	});
}

void Handler::processPermissionRequests() {
	if (_destroying || _permissionAsking || _permissionRequests.empty()) {
		return;
	}
	auto request = std::move(_permissionRequests.front());
	_permissionRequests.erase(_permissionRequests.begin());
	const auto key = std::pair(request.origin, request.kind);
	const auto type = (request.kind == COREWEBVIEW2_PERMISSION_KIND_CAMERA)
		? PermissionType::Camera
		: (request.kind == COREWEBVIEW2_PERMISSION_KIND_GEOLOCATION)
		? PermissionType::Geolocation
		: PermissionType::Microphone;
	const auto done = crl::guard(this, [=](bool allowed) {
		if (_destroying) {
			return;
		} else if (allowed) {
			_allowedPermissions.emplace(key);
		}
		_permissionAsking = false;
		request.args->put_State(allowed
			? COREWEBVIEW2_PERMISSION_STATE_ALLOW
			: COREWEBVIEW2_PERMISSION_STATE_DENY);
		// The answering popup is still finishing while this callback runs.
		crl::on_main(this, [=] {
			processPermissionRequests();
		});
		request.deferral->Complete();
	});
	_permissionAsking = true;
	if (_allowedPermissions.contains(key)) {
		done(true);
	} else {
		_permissionHandler(type, done);
	}
}

constexpr auto kResourceSizeLimit = 8 * 1024 * 1024;
constexpr auto kRecordingSizeLimit = 64 * 1024 * 1024;
constexpr auto kRecordingFileLimit = 3000;
constexpr auto kConcurrentResourceLimit = 32;

struct ResourceRecording {
	PageResources resources;
	Fn<void(PageResources)> done;
	QSet<QByteArray> scriptHashes;
	int pending = 0;
	int pendingNetwork = 0;
	qsizetype bytes = 0;
	bool acceptingScripts = true;
	QMap<QString, QJsonObject> requests;

	void addResource(QString name, QString url, QByteArray content) {
		if (content.size() > kResourceSizeLimit
			|| bytes + content.size() > kRecordingSizeLimit
			|| resources.files.size() >= kRecordingFileLimit) {
			++resources.skipped;
			return;
		}
		if (name.endsWith(QStringLiteral(".js"))
			|| name.endsWith(QStringLiteral(".mjs"))) {
			const auto hash = QCryptographicHash::hash(
				content, QCryptographicHash::Sha256);
			if (scriptHashes.contains(hash)) {
				return;
			}
			scriptHashes.insert(hash);
		}
		bytes += content.size();
		resources.files.push_back({
			std::move(name), std::move(url), std::move(content),
		});
	}

	void finishIfReady() {
		if (!pending && done) {
			crl::on_main([
				callback = std::exchange(done, {}),
				result = std::move(resources)
			]() mutable {
				callback(std::move(result));
			});
		}
	}
};

bool CallRecordingDevTools(
		ICoreWebView2 *webview,
		PCWSTR method,
		PCWSTR params,
		Fn<void(bool, PCWSTR)> done) {
	using Completed = ICoreWebView2CallDevToolsProtocolMethodCompletedHandler;
	const auto handler = Microsoft::WRL::Callback<Completed>(
		[done = std::move(done)](HRESULT result, PCWSTR json) mutable {
			done(SUCCEEDED(result), json);
			return S_OK;
		});
	return handler && SUCCEEDED(webview->CallDevToolsProtocolMethod(
		method, params, handler.Get()));
}

bool PrivateField(const QString &key) {
	static const auto pattern = QRegularExpression(
		u"auth|cookie|token|password|passcode|secret|session|api[-_]?key|init[-_]?data|tgwebapp|signature|csrf|^hash$|^code$"_q,
		QRegularExpression::CaseInsensitiveOption);
	return pattern.match(key).hasMatch();
}

QJsonValue CleanNetworkValue(QJsonValue value) {
	if (value.isObject()) {
		auto object = value.toObject();
		for (auto i = object.begin(); i != object.end(); ++i) {
			i.value() = PrivateField(i.key())
				? QJsonValue(u"[hidden]"_q)
				: CleanNetworkValue(i.value());
		}
		return object;
	} else if (value.isArray()) {
		auto result = QJsonArray();
		for (const auto item : value.toArray()) {
			result.append(CleanNetworkValue(item));
		}
		return result;
	}
	return value;
}

QString CleanUrl(QString address) {
	auto url = QUrl(address);
	url.setUserInfo(QString());
	url.setFragment(QString());
	auto query = QUrlQuery();
	for (const auto &item : QUrlQuery(url).queryItems()) {
		query.addQueryItem(item.first,
			PrivateField(item.first) ? u"[hidden]"_q : item.second);
	}
	url.setQuery(query);
	return url.toString(QUrl::FullyEncoded);
}

QJsonValue NetworkBody(const QString &body, const QString &mime) {
	const auto json = QJsonDocument::fromJson(body.toUtf8());
	if (!json.isNull()) {
		return CleanNetworkValue(json.isArray()
			? QJsonValue(json.array())
			: QJsonValue(json.object()));
	} else if (mime.startsWith(u"application/x-www-form-urlencoded"_q)) {
		return QUrl(CleanUrl(u"https://local.invalid/?"_q + body)).query();
	}
	if (body.isEmpty()) {
		return QString();
	}
	if (mime.startsWith(u"text/"_q) && !PrivateField(body)) {
		return body;
	}
	return u"[unsupported or sensitive body omitted]"_q;
}

void SaveRequest(
		const std::shared_ptr<ResourceRecording> &recording,
		const QJsonObject &entry) {
	recording->addResource(
		u"xhr.json"_q,
		entry.value(u"url"_q).toString(),
		QJsonDocument(entry).toJson());
}

void NetworkEvent(
		ICoreWebView2 *webview,
		const std::shared_ptr<ResourceRecording> &recording,
		const QString &event,
		const QJsonObject &data) {
	const auto id = data.value(u"requestId"_q).toString();
	auto &requests = recording->requests;
	if (event == u"Network.requestWillBeSent"_q) {
		const auto type = data.value(u"type"_q).toString();
		if (type != u"XHR"_q && type != u"Fetch"_q) {
			return;
		}
		if (requests.size() >= 512) {
			++recording->resources.skipped;
			return;
		}
		const auto request = data.value(u"request"_q).toObject();
		const auto headers = request.value(u"headers"_q).toObject();
		auto mime = QString();
		for (auto i = headers.begin(); i != headers.end(); ++i) {
			if (i.key().toLower() == u"content-type"_q) {
				mime = i.value().toString();
			}
		}
		requests.insert(id, QJsonObject{
			{ u"type"_q, type },
			{ u"requestId"_q, id },
			{ u"timestamp"_q, data.value(u"wallTime"_q) },
			{ u"url"_q, CleanUrl(request.value(u"url"_q).toString()) },
			{ u"method"_q, request.value(u"method"_q) },
			{ u"headers"_q, CleanNetworkValue(headers) },
			{ u"payload"_q, NetworkBody(request.value(u"postData"_q).toString(), mime) },
		});
		return;
	}
	if (!requests.contains(id)) {
		return;
	}
	if (event == u"Network.responseReceived"_q) {
		const auto response = data.value(u"response"_q).toObject();
		auto &entry = requests[id];
		entry.insert(u"status"_q, response.value(u"status"_q));
		entry.insert(u"mimeType"_q, response.value(u"mimeType"_q));
		entry.insert(u"responseHeaders"_q, CleanNetworkValue(response.value(u"headers"_q)));
		entry.insert(u"timing"_q, response.value(u"timing"_q));
		return;
	}
	auto entry = requests.take(id);
	if (event == u"Network.loadingFailed"_q) {
		entry.insert(u"error"_q, data.value(u"errorText"_q));
		SaveRequest(recording, entry);
		return;
	}
	const auto params = QJsonDocument(QJsonObject{
		{ u"requestId"_q, id },
	}).toJson(QJsonDocument::Compact);
	const auto wide = ToWide(params.toStdString());
	++recording->pending;
	const auto finish = [recording, entry](bool success, PCWSTR result) {
		auto row = entry;
		const auto response = (success && result)
			? QJsonDocument::fromJson(QString::fromWCharArray(result).toUtf8()).object()
			: QJsonObject();
		if (response.contains(u"body"_q)) {
			auto body = response.value(u"body"_q).toString();
			if (response.value(u"base64Encoded"_q).toBool()) {
				body = QString::fromUtf8(QByteArray::fromBase64(body.toLatin1()));
			}
			row.insert(u"response"_q, NetworkBody(body, row.value(u"mimeType"_q).toString()));
		} else {
			row.insert(u"error"_q, u"Response body unavailable"_q);
		}
		SaveRequest(recording, row);
		--recording->pending;
		recording->finishIfReady();
	};
	if (!CallRecordingDevTools(webview, L"Network.getResponseBody", wide.c_str(), finish)) {
		finish(false, nullptr);
	}
}

void RecordPageScript(
		ICoreWebView2 *webview,
		ICoreWebView2DevToolsProtocolEventReceivedEventArgs *args,
		const std::shared_ptr<ResourceRecording> &recording) {
	auto json = base::CoTaskMemString();
	if (FAILED(args->get_ParameterObjectAsJson(json.put())) || !json) {
		++recording->resources.skipped;
		return;
	}
	const auto script = QJsonDocument::fromJson(
		QByteArray::fromStdString(FromWide(json))).object();
	const auto id = script.value(QStringLiteral("scriptId")).toString();
	auto url = QUrl(script.value(QStringLiteral("url")).toString());
	// Ignore host scripts injected without a web URL and scripts in isolated
	// worlds. Keep both external scripts and scripts embedded in web pages.
	const auto context = script.value(
		QStringLiteral("executionContextAuxData")).toObject();
	if (id.isEmpty()
		|| (url.scheme() != QStringLiteral("http")
			&& url.scheme() != QStringLiteral("https"))
		|| (context.contains(QStringLiteral("isDefault"))
			&& !context.value(QStringLiteral("isDefault")).toBool())
		|| script.value(QStringLiteral("scriptLanguage")).toString()
			== QStringLiteral("WebAssembly")) {
		return;
	}
	if (script.value(QStringLiteral("length")).toInt() > kResourceSizeLimit
		|| recording->pending + recording->resources.files.size()
			>= kRecordingFileLimit
		|| recording->bytes >= kRecordingSizeLimit) {
		++recording->resources.skipped;
		return;
	}
	url.setUserInfo(QString());
	url.setQuery(QString());
	url.setFragment(QString());
	auto name = url.fileName().left(100);
	if (!name.endsWith(QStringLiteral(".js"), Qt::CaseInsensitive)
		&& !name.endsWith(QStringLiteral(".mjs"), Qt::CaseInsensitive)) {
		name += QStringLiteral(".js");
	}
	const auto params = QJsonDocument(QJsonObject{
		{ QStringLiteral("scriptId"), id },
	}).toJson(QJsonDocument::Compact);
	const auto wide = ToWide(params.toStdString());
	++recording->pending;
	if (!CallRecordingDevTools(
			webview,
			L"Debugger.getScriptSource",
			wide.c_str(),
			[recording, name, url = url.toString(QUrl::FullyEncoded)](
					bool success,
					PCWSTR result) {
				const auto source = (success && result)
					? QJsonDocument::fromJson(
						QString::fromWCharArray(result).toUtf8()).object()
						.value(QStringLiteral("scriptSource"))
					: QJsonValue();
				if (source.isString()) {
					recording->addResource(name, url, source.toString().toUtf8());
				} else {
					++recording->resources.skipped;
				}
				--recording->pending;
				recording->finishIfReady();
			})) {
		--recording->pending;
		++recording->resources.skipped;
	}
}

QString ResourceExtension(const QString &mime, const QString &path) {
	if (mime == QStringLiteral("text/html")
		|| mime == QStringLiteral("application/xhtml+xml")) {
		return QStringLiteral("html");
	} else if (mime == QStringLiteral("text/css")) {
		return QStringLiteral("css");
	} else if (mime.endsWith(QStringLiteral("javascript"))
		|| mime.endsWith(QStringLiteral("ecmascript"))) {
		return QStringLiteral("js");
	} else if (mime == QStringLiteral("application/wasm")) {
		return QStringLiteral("wasm");
	} else if (mime.startsWith(QStringLiteral("image/"))) {
		return mime == QStringLiteral("image/svg+xml")
			? QStringLiteral("svg")
			: mime.mid(6);
	} else if (mime.startsWith(QStringLiteral("font/"))) {
		return mime.mid(5);
	} else if (mime.isEmpty() || mime == QStringLiteral("text/plain")
		|| mime == QStringLiteral("application/octet-stream")) {
		const auto suffix = path.section(QLatin1Char('.'), -1).toLower();
		if (suffix == QStringLiteral("js") || suffix == QStringLiteral("mjs")
			|| suffix == QStringLiteral("css")
			|| suffix == QStringLiteral("wasm")) {
			return suffix;
		}
	}
	return {};
}

void RecordPageResource(
		ICoreWebView2WebResourceResponseReceivedEventArgs *args,
		const std::shared_ptr<ResourceRecording> &recording) {
	auto request = winrt::com_ptr<ICoreWebView2WebResourceRequest>();
	auto response = winrt::com_ptr<ICoreWebView2WebResourceResponseView>();
	auto headers = winrt::com_ptr<ICoreWebView2HttpResponseHeaders>();
	auto type = base::CoTaskMemString();
	auto uri = base::CoTaskMemString();
	auto status = 0;
	auto hasType = FALSE;
	if (FAILED(args->get_Request(request.put())) || !request
		|| FAILED(request->get_Uri(uri.put())) || !uri
		|| FAILED(args->get_Response(response.put())) || !response
		|| FAILED(response->get_StatusCode(&status))
		|| status < 200 || status >= 300
		|| FAILED(response->get_Headers(headers.put())) || !headers
		|| FAILED(headers->Contains(L"Content-Type", &hasType))
		|| (hasType && FAILED(headers->GetHeader(L"Content-Type", type.put())))) {
		return;
	}
	auto url = QUrl(QString::fromStdString(FromWide(uri)));
	if (url.scheme() != QStringLiteral("https")
		&& url.scheme() != QStringLiteral("http")) {
		return;
	}
	const auto mime = (type ? QString::fromStdString(FromWide(type)) : QString())
		.section(QLatin1Char(';'), 0, 0).trimmed().toLower();
	const auto extension = ResourceExtension(mime, url.fileName());
	if (extension.isEmpty()) {
		return;
	}
	if (recording->pendingNetwork >= kConcurrentResourceLimit
		|| recording->resources.files.size() + recording->pending
			>= kRecordingFileLimit
		|| recording->bytes >= kRecordingSizeLimit) {
		++recording->resources.skipped;
		return;
	}
	// Keep resource locations without query strings, credentials or fragments.
	url.setUserInfo(QString());
	url.setQuery(QString());
	url.setFragment(QString());
	auto name = url.fileName();
	const auto dot = name.lastIndexOf(QLatin1Char('.'));
	if (dot > 0) {
		name.truncate(dot);
	}
	name = (name.isEmpty() ? QStringLiteral("resource") : name.left(100))
		+ QLatin1Char('.') + extension;
	using Completed = ICoreWebView2WebResourceResponseViewGetContentCompletedHandler;
	const auto callback = Microsoft::WRL::Callback<Completed>(
		[recording, url = url.toString(QUrl::FullyEncoded), name](
				HRESULT error,
				IStream *stream) -> HRESULT {
			auto content = QByteArray();
			if (SUCCEEDED(error) && stream) {
				char buffer[16 * 1024];
				auto count = ULONG();
				while (SUCCEEDED(error = stream->Read(
						buffer, sizeof(buffer), &count)) && count) {
					if (content.size() + count > kResourceSizeLimit
						|| recording->bytes + content.size() + count
							> kRecordingSizeLimit) {
						error = E_FAIL;
						break;
					}
					content.append(buffer, count);
				}
			}
			if (SUCCEEDED(error) && stream) {
				recording->addResource(name, url, std::move(content));
			} else {
				++recording->resources.skipped;
			}
			--recording->pending;
			--recording->pendingNetwork;
			recording->finishIfReady();
			return S_OK;
		});
	++recording->pending;
	++recording->pendingNetwork;
	if (!callback || FAILED(response->GetContent(callback.Get()))) {
		--recording->pending;
		--recording->pendingNetwork;
		++recording->resources.skipped;
	}
}

class Instance final : public Interface, public base::has_weak_ptr {
public:
	explicit Instance(Config &&config);
	~Instance();

	[[nodiscard]] bool failed() const;

	void navigate(std::string url) override;
	void navigateToData(std::string id) override;
	void reload() override;
	[[nodiscard]] bool canCapturePageArchive() const override;
	bool capturePageArchive(Fn<void(QByteArray)> done) override;
	void enablePageTools() override;
	[[nodiscard]] bool canUsePageTools() const override;
	bool openDeveloperTools() override;
	bool startResourceRecording() override;
	void recordBeforeNavigation(Fn<void(bool)> done) override;
	bool stopResourceRecording(Fn<void(PageResources)> done) override;

	void init(std::string js) override;
	void initAllFrames(std::string js) override;
	void eval(std::string js) override;

	void focus() override;
	void setInteractionHandler(Fn<void()> handler) override;

	QWidget *widget() override;

	void refreshNavigationHistoryState() override;
	auto navigationHistoryState()
	-> rpl::producer<NavigationHistoryState> override;

	void setOpaqueBg(QColor opaqueBg) override;

	[[nodiscard]] ZoomController *zoomController() override;

private:
	struct NavigateToUrl {
		std::string url;
	};
	struct NavigateToData {
		std::string id;
	};
	struct InitScript {
		std::string script;
	};
	struct EvalScript {
		std::string script;
	};

	using ReadyStep = std::variant<
		NavigateToUrl,
		NavigateToData,
		InitScript,
		EvalScript>;

	void start(Config &&config);
	[[nodiscard]] bool ready() const;
	void processReadySteps();
	void processNextReadyStep();
	void resizeToWindow();
	void startScriptRecording(const std::shared_ptr<ResourceRecording> &recording);

	base::Timer _keepActiveTimer;
	base::unique_qptr<QWindow> _window;
	HWND _handle = nullptr;
	winrt::com_ptr<IUnknown> _ownedHandler;
	Handler *_handler = nullptr;
	std::vector<ReadyStep> _waitingForReady;
	base::unique_qptr<QWidget> _widget;
	bool _pendingFocus = false;
	bool _readyFlag = false;
	bool _readyProcessed = false;
	Fn<void(bool)> _beforeNavigation;
	bool _networkPending = false;
	bool _initPending = false;
	bool _processingSteps = false;
	bool _hidden = false;
	bool _pageToolsAllowed = false;
	bool _pageToolsEnabled = false;
	std::shared_ptr<ResourceRecording> _resourceRecording;
	EventRegistrationToken _resourceResponseToken = {};
	winrt::com_ptr<ICoreWebView2DevToolsProtocolEventReceiver> _scriptParsed;
	EventRegistrationToken _scriptParsedToken = {};
	struct NetworkSubscription {
		winrt::com_ptr<ICoreWebView2DevToolsProtocolEventReceiver> receiver;
		EventRegistrationToken token = {};
	};
	std::vector<NetworkSubscription> _networkSubscriptions;
	Fn<void()> _interactionHandler;
	WNDPROC _originalWndProc = nullptr;

};

Instance::Instance(Config &&config)
: _keepActiveTimer([=] {
	if (_handler) {
		KeepProcessesActive(_handler->environment());
	}
})
, _window(MakeFramelessWindow())
, _handle(HWND(_window->winId()))
, _hidden(config.mode == WindowMode::Hidden)
, _pageToolsAllowed(!_hidden && config.restrictedOrigin.empty()) {
	if (!_hidden) {
		_widget.reset(
			QWidget::createWindowContainer(
				_window,
				config.parent,
				Qt::FramelessWindowHint));
	}
	CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

	init("if(window===window.top){window.external={invoke:s=>window.chrome.webview.postMessage(s)}}");
	start(std::move(config));
}

Instance::~Instance() {
	_keepActiveTimer.cancel();
	if (_originalWndProc && _handle) {
		SetWindowLongPtrW(
			_handle,
			GWLP_WNDPROC,
			reinterpret_cast<LONG_PTR>(_originalWndProc));
		RemovePropW(_handle, L"WebviewOrigProc");
		RemovePropW(_handle, L"WebviewInstance");
	}
	if (_handler) {
		_handler->setDestroying();
		if (_handler->valid()) {
			_handler->controller()->Close();
		}
		_handler = nullptr;
	}
	CoUninitialize();
}

void Instance::start(Config &&config) {
	auto options = winrt::com_ptr<ICoreWebView2EnvironmentOptions>(
		Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>().Detach(),
		winrt::take_ownership_from_abi);
	// Avoid Windows account lockouts: crbug.com/541310282.
	// File choosers in panels under 400x300: WebView2Feedback issue 5797.
	options->put_AdditionalBrowserArguments(config.restrictedOrigin.empty()
		? L"--disable-features=ElasticOverscroll,AutofillAiWalletPrivatePasses,"
			L"FileChooserMinWindowSize"
		: L"--disable-features=ElasticOverscroll,AutofillAiWalletPrivatePasses,"
			L"FileChooserMinWindowSize,msSmartScreenProtection "
			L"--force-webrtc-ip-handling-policy=disable_non_proxied_udp "
			L"--mute-audio");
	if (_hidden && !config.restrictedOrigin.empty()) {
		_keepActiveTimer.callEach(kKeepActiveInterval);
	}

	const auto wpath = ToWide(config.userDataPath);
	auto pin = winrt::file_handle();
	if (!config.restrictedOrigin.empty() && !wpath.empty()) {
		if (CreateEngineFolder(wpath)) {
			pin = PinDirectory(wpath);
		}
		if (!pin) {
			return;
		}
	}
	auto handler = (Handler*)nullptr;
	const auto ready = [=] {
		_readyFlag = true;
		if (_handler) {
			processReadySteps();
		}
	};
	auto owned = winrt::make<Handler>(
		config,
		_handle,
		std::move(pin),
		[&](not_null<Handler*> that) { handler = that; },
		crl::guard(this, ready));
	const auto result = CreateCoreWebView2EnvironmentWithOptions(
		nullptr,
		wpath.empty() ? nullptr : wpath.c_str(),
		options.get(),
		handler);
	if (result == S_OK) {
		_ownedHandler = std::move(owned);
		_handler = handler;
		if (_readyFlag) {
			processReadySteps();
		}
	}
}

bool Instance::failed() const {
	return !_handler;
}

void Instance::processReadySteps() {
	Expects(ready());

	const auto guard = base::make_weak(this);
	if (!_handler->valid()) {
		_widget = nullptr;
		_handle = nullptr;
		_window = nullptr;
		_handler = nullptr;
		base::take(_ownedHandler);
		return;
	}
	if (guard) {
		_handler->controller()->put_IsVisible(_hidden ? FALSE : TRUE);
	}
	if (const auto widget = guard ? _widget.get() : nullptr) {
		base::install_event_filter(widget, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::Resize || e->type() == QEvent::Move) {
				InvokeQueued(widget, [=] { resizeToWindow(); });
			}
			return base::EventFilterResult::Continue;
		});
		resizeToWindow();
	}
	if (guard && _interactionHandler) {
		const auto weak = base::make_weak(this);
		_originalWndProc = reinterpret_cast<WNDPROC>(
			SetWindowLongPtrW(
				_handle,
				GWLP_WNDPROC,
				reinterpret_cast<LONG_PTR>(+[](
						HWND hwnd,
						UINT msg,
						WPARAM wParam,
						LPARAM lParam) -> LRESULT {
					if (msg == WM_PARENTNOTIFY) {
						const auto event = LOWORD(wParam);
						if (event == WM_LBUTTONDOWN
							|| event == WM_RBUTTONDOWN
							|| event == WM_MBUTTONDOWN) {
							const auto instance = reinterpret_cast<Instance*>(
								GetPropW(hwnd, L"WebviewInstance"));
							if (instance && instance->_interactionHandler) {
								instance->_interactionHandler();
							}
						}
					}
					const auto original = reinterpret_cast<WNDPROC>(
						GetPropW(hwnd, L"WebviewOrigProc"));
					return original
						? CallWindowProcW(original, hwnd, msg, wParam, lParam)
						: DefWindowProcW(hwnd, msg, wParam, lParam);
				})));
		SetPropW(
			_handle,
			L"WebviewOrigProc",
			reinterpret_cast<HANDLE>(_originalWndProc));
		SetPropW(
			_handle,
			L"WebviewInstance",
			reinterpret_cast<HANDLE>(this));

		auto token = ::EventRegistrationToken();
		_handler->controller()->add_AcceleratorKeyPressed(
			Microsoft::WRL::Callback<
				ICoreWebView2AcceleratorKeyPressedEventHandler>(
				[weak](
						ICoreWebView2Controller*,
						ICoreWebView2AcceleratorKeyPressedEventArgs *args
						) -> HRESULT {
					const auto that = weak.get();
					if (!that) {
						return S_OK;
					}
					auto kind = COREWEBVIEW2_KEY_EVENT_KIND{};
					args->get_KeyEventKind(&kind);
					if (kind == COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN
						|| kind == COREWEBVIEW2_KEY_EVENT_KIND_SYSTEM_KEY_DOWN) {
						auto key = UINT();
						args->get_VirtualKey(&key);
						if (kind == COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN
							&& key == VK_F12
							&& that->canUsePageTools()) {
							args->put_Handled(TRUE);
							crl::on_main([weak] {
								if (const auto instance = weak.get()) {
									instance->openDeveloperTools();
								}
							});
						} else if (that->_interactionHandler) {
							that->_interactionHandler();
						}
					}
					return S_OK;
				}).Get(),
			&token);
	}
	if (guard) {
		_readyProcessed = true;
		processNextReadyStep();
	}
	if (guard && _pendingFocus) {
		focus();
	}
}

void Instance::processNextReadyStep() {
	if (!ready()
		|| !_readyProcessed
		|| _networkPending
		|| _initPending
		|| _processingSteps) {
		return;
	}
	_processingSteps = true;
	const auto guard = base::make_weak(this);
	if (_beforeNavigation) {
		if (!startResourceRecording()) {
			auto done = std::exchange(_beforeNavigation, {});
			done(false);
		}
		if (!guard) {
			return;
		}
		if (_networkPending) {
			_processingSteps = false;
			return;
		}
	}
	while (!_waitingForReady.empty()) {
		auto step = std::move(_waitingForReady.front());
		_waitingForReady.erase(_waitingForReady.begin());
		auto pending = false;
		v::match(step, [&](const NavigateToUrl &data) {
			const auto wide = ToWide(data.url);
			_handler->webview()->Navigate(wide.c_str());
		}, [&](const NavigateToData &data) {
			auto full = std::string();
			full.reserve(kDataUrlPrefix.size() + data.id.size());
			full.append(kDataUrlPrefix);
			full.append(data.id);
			const auto wide = ToWide(full);
			_handler->webview()->Navigate(wide.c_str());
		}, [&](const InitScript &data) {
			const auto weak = base::make_weak(this);
			const auto wide = ToWide(data.script);
			_initPending = true;
			const auto result
				= _handler->webview()->AddScriptToExecuteOnDocumentCreated(
					wide.c_str(),
					Microsoft::WRL::Callback<
						ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler>(
							[weak](HRESULT, PCWSTR) -> HRESULT {
								if (const auto that = weak.get()) {
									that->_initPending = false;
									that->processNextReadyStep();
								}
								return S_OK;
							}).Get());
			if (result == S_OK && _initPending) {
				pending = true;
			} else {
				_initPending = false;
			}
		}, [&](const EvalScript &data) {
			const auto wide = ToWide(data.script);
			_handler->webview()->ExecuteScript(wide.c_str(), nullptr);
		});
		if (!guard) {
			return;
		} else if (pending) {
			_processingSteps = false;
			return;
		}
	}
	_processingSteps = false;
}

bool Instance::ready() const {
	return _handle && _handler && _readyFlag;
}

void Instance::navigate(std::string url) {
	_waitingForReady.push_back(NavigateToUrl{ std::move(url) });
	processNextReadyStep();
}

void Instance::navigateToData(std::string id) {
	_waitingForReady.push_back(NavigateToData{ std::move(id) });
	processNextReadyStep();
}

void Instance::reload() {
	if (ready()) {
		_handler->webview()->Reload();
	}
}

void Instance::resizeToWindow() {
	auto bounds = RECT{};
	GetClientRect(_handle, &bounds);
	_handler->controller()->put_Bounds(bounds);
}

bool Instance::canCapturePageArchive() const {
	return ready() && _handler->webview();
}

bool Instance::capturePageArchive(Fn<void(QByteArray)> done) {
	if (!canCapturePageArchive()) {
		return false;
	}
	using Handler = ICoreWebView2CallDevToolsProtocolMethodCompletedHandler;
	const auto completed = Microsoft::WRL::Callback<Handler>(
		[done = std::move(done)](HRESULT error, LPCWSTR result) -> HRESULT {
			auto archive = QByteArray();
			if (SUCCEEDED(error) && result) {
				const auto response = QJsonDocument::fromJson(
					QString::fromWCharArray(result).toUtf8());
				archive = response.object().value(
					QStringLiteral("data")).toString().toUtf8();
			}
			crl::on_main([done, archive = std::move(archive)]() mutable {
				done(std::move(archive));
			});
			return S_OK;
		});
	return completed && SUCCEEDED(_handler->webview()->CallDevToolsProtocolMethod(
		L"Page.captureSnapshot",
		LR"({"format":"mhtml"})",
		completed.Get()));
}

void Instance::enablePageTools() {
	_pageToolsEnabled = _pageToolsAllowed;
}

bool Instance::canUsePageTools() const {
	return _pageToolsEnabled && ready() && _handler->webview();
}

bool Instance::openDeveloperTools() {
	return canUsePageTools()
		&& SUCCEEDED(_handler->webview()->OpenDevToolsWindow());
}

void Instance::recordBeforeNavigation(Fn<void(bool)> done) {
	_beforeNavigation = std::move(done);
	processNextReadyStep();
}

bool Instance::startResourceRecording() {
	if (!canUsePageTools() || _resourceRecording) {
		return false;
	}
	const auto webview = _handler->webview().try_as<ICoreWebView2_2>();
	if (!webview) {
		return false;
	}
	using Received = ICoreWebView2WebResourceResponseReceivedEventHandler;
	const auto recording = std::make_shared<ResourceRecording>();
	const auto weak = base::make_weak(this);
	const auto callback = Microsoft::WRL::Callback<Received>(
		[weak, session = std::weak_ptr<ResourceRecording>(recording)](
				ICoreWebView2*,
				ICoreWebView2WebResourceResponseReceivedEventArgs *args
				) -> HRESULT {
			const auto instance = weak.get();
			if (const auto current = session.lock()
				; current && instance && instance->_resourceRecording == current) {
				RecordPageResource(args, current);
			}
			return S_OK;
		});
	if (!callback || FAILED(webview->add_WebResourceResponseReceived(
			callback.Get(), &_resourceResponseToken))) {
		return false;
	}
	_resourceRecording = recording;
	for (const auto event : {
			L"Network.requestWillBeSent",
			L"Network.responseReceived",
			L"Network.loadingFinished",
			L"Network.loadingFailed" }) {
		using Listener = ICoreWebView2DevToolsProtocolEventReceivedEventHandler;
		const auto listener = Microsoft::WRL::Callback<Listener>(
			[session = std::weak_ptr<ResourceRecording>(recording),
				name = QString::fromWCharArray(event)](
					ICoreWebView2 *sender,
					ICoreWebView2DevToolsProtocolEventReceivedEventArgs *args) {
				const auto current = session.lock();
				auto json = base::CoTaskMemString();
				if (current && current->acceptingScripts
					&& SUCCEEDED(args->get_ParameterObjectAsJson(json.put())) && json) {
					NetworkEvent(sender, current, name, QJsonDocument::fromJson(
						QByteArray::fromStdString(FromWide(json))).object());
				}
				return S_OK;
			});
		auto subscription = NetworkSubscription();
		if (!listener || FAILED(webview->GetDevToolsProtocolEventReceiver(
				event, subscription.receiver.put())) || !subscription.receiver
			|| FAILED(subscription.receiver->add_DevToolsProtocolEventReceived(
				listener.Get(), &subscription.token))) {
			++recording->resources.skipped;
			break;
		}
		_networkSubscriptions.push_back(std::move(subscription));
	}
	startScriptRecording(recording);
	_networkPending = bool(_beforeNavigation);
	const auto enabled = [weak, recording](bool ok, PCWSTR) {
		if (!ok) {
			++recording->resources.skipped;
		}
		if (const auto instance = weak.get()
			; instance && instance->_networkPending
			&& instance->_resourceRecording == recording) {
			instance->_networkPending = false;
			auto done = std::exchange(instance->_beforeNavigation, {});
			done(true);
			if (const auto strong = weak.get()) {
				strong->processNextReadyStep();
			}
		}
	};
	if (!CallRecordingDevTools(webview.get(), L"Network.enable",
			LR"({"maxPostDataSize":1048576})", enabled)) {
		enabled(false, nullptr);
	}
	return true;
}

void Instance::startScriptRecording(
		const std::shared_ptr<ResourceRecording> &recording) {
	const auto webview = _handler->webview();
	using Received = ICoreWebView2DevToolsProtocolEventReceivedEventHandler;
	const auto callback = Microsoft::WRL::Callback<Received>(
		[session = std::weak_ptr<ResourceRecording>(recording)](
				ICoreWebView2 *sender,
				ICoreWebView2DevToolsProtocolEventReceivedEventArgs *args) {
			if (const auto current = session.lock()
				; current && current->acceptingScripts) {
				RecordPageScript(sender, args, current);
			}
			return S_OK;
		});
	if (!callback || FAILED(webview->GetDevToolsProtocolEventReceiver(
			L"Debugger.scriptParsed", _scriptParsed.put())) || !_scriptParsed
		|| FAILED(_scriptParsed->add_DevToolsProtocolEventReceived(
			callback.Get(), &_scriptParsedToken))) {
		++recording->resources.skipped;
		_scriptParsed = nullptr;
		return;
	}
	++recording->pending;
	if (!CallRecordingDevTools(
			webview.get(), L"Debugger.enable", L"{}", [recording](bool ok, PCWSTR) {
				if (!ok) {
					++recording->resources.skipped;
				}
				--recording->pending;
				recording->finishIfReady();
			})) {
		--recording->pending;
		++recording->resources.skipped;
	}
}

bool Instance::stopResourceRecording(Fn<void(PageResources)> done) {
	if (!_resourceRecording) {
		return false;
	}
	const auto recording = std::exchange(_resourceRecording, nullptr);
	recording->acceptingScripts = false;
	for (const auto &subscription : _networkSubscriptions) {
		subscription.receiver->remove_DevToolsProtocolEventReceived(subscription.token);
	}
	_networkSubscriptions.clear();
	for (auto entry : recording->requests) {
		entry.insert(u"error"_q, u"Recording stopped before completion"_q);
		SaveRequest(recording, entry);
	}
	recording->requests.clear();
	if (canUsePageTools()) {
		if (const auto webview = _handler->webview().try_as<ICoreWebView2_2>()) {
			webview->remove_WebResourceResponseReceived(_resourceResponseToken);
		}
	}
	const auto debugger = bool(_scriptParsed);
	if (_scriptParsed) {
		_scriptParsed->remove_DevToolsProtocolEventReceived(_scriptParsedToken);
		_scriptParsed = nullptr;
	}
	const auto weak = base::make_weak(this);
	recording->done = [weak, debugger, done = std::move(done)](
			PageResources result) mutable {
		if (const auto instance = weak.get()
			; instance && instance->canUsePageTools()) {
			CallRecordingDevTools(instance->_handler->webview().get(),
				L"Network.disable", L"{}", [](bool, PCWSTR) {});
			if (debugger) {
				CallRecordingDevTools(
					instance->_handler->webview().get(),
					L"Debugger.disable",
					L"{}",
					[](bool, PCWSTR) {});
			}
		}
		done(std::move(result));
	};
	++recording->pending;
	if (!capturePageArchive([recording](QByteArray archive) {
			if (archive.isEmpty() || archive.size() > kRecordingSizeLimit) {
				++recording->resources.skipped;
			} else {
				recording->resources.pageArchive = std::move(archive);
			}
			--recording->pending;
			recording->finishIfReady();
		})) {
		--recording->pending;
		++recording->resources.skipped;
	}
	recording->finishIfReady();
	return true;
}

void Instance::init(std::string js) {
	_waitingForReady.push_back(InitScript{ std::move(js) });
	processNextReadyStep();
}

void Instance::initAllFrames(std::string js) {
	init(std::move(js));
}

void Instance::eval(std::string js) {
	_waitingForReady.push_back(EvalScript{ std::move(js) });
	processNextReadyStep();
}

void Instance::focus() {
	if (_hidden) {
		return;
	}
	if (_window) {
		_window->requestActivate();
	}
	if (_handle) {
		SetForegroundWindow(_handle);
		SetFocus(_handle);
	}
	if (!ready()) {
		_pendingFocus = true;
		return;
	}
	_handler->controller()->MoveFocus(
		COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
}

QWidget *Instance::widget() {
	return _widget.get();
}

void Instance::refreshNavigationHistoryState() {
	// Not needed here, there are events.
}

auto Instance::navigationHistoryState()
-> rpl::producer<NavigationHistoryState> {
	return _handler
		? _handler->navigationHistoryState()
		: rpl::single(NavigationHistoryState());
}

ZoomController *Instance::zoomController() {
	return _handler->zoomController();
}

void Instance::setOpaqueBg(QColor opaqueBg) {
	if (_handler) {
		_handler->setOpaqueBg(opaqueBg);
	}
}

void Instance::setInteractionHandler(Fn<void()> handler) {
	_interactionHandler = std::move(handler);
}

} // namespace

bool Supported() {
	if (base::options::value<bool>(kOptionWebviewLegacyEdge)) {
		return false;
	}
	auto version = LPWSTR(nullptr);
	const auto result = GetAvailableCoreWebView2BrowserVersionString(
		nullptr,
		&version);
	return (result == S_OK);
}

std::unique_ptr<Interface> CreateInstance(Config config) {
	if (!Supported()) {
		return nullptr;
	}
	auto result = std::make_unique<Instance>(std::move(config));
	return result->failed() ? nullptr : std::move(result);
}

} // namespace Webview::EdgeChromium
