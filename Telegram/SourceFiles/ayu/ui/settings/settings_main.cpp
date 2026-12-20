// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/ui/settings/settings_main.h"
#include "ayu/ui/freezgram_ai.h"

#include "settings/sections/settings_main.h"
#include "lang_auto.h"
#include "ayu/ayu_settings.h"
#include "ayu/ui/ayu_logo.h"
#include "ayu/ui/settings/settings_appearance.h"
#include "ayu/ui/settings/settings_ayu.h"
#include "ayu/ui/settings/settings_chats.h"
#include "ayu/ui/settings/settings_filters.h"
#include "ayu/ui/settings/settings_general.h"
#include "ayu/ui/settings/settings_other.h"
#include "ayu/ui/settings/ayu_builder.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "data/data_user.h"
#include "main/main_account.h"
#include "main/main_session.h"
#include "core/file_utilities.h"
#include "core/version.h"
#include "lang/lang_keys.h"
#include "main/main_domain.h"
#include "settings/sections/settings_active_sessions.h"
#include "settings/settings_builder.h"
#include "settings/settings_common.h"
#include "styles/style_ayu_settings.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"
#include "window/window_session_controller_link_info.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QUrl>

namespace Settings {

using namespace Builder;

namespace {

constexpr auto kMiniAppInspectorPref = "freezgram.miniAppInspector";
constexpr auto kMiniAppAutoRecordingPref = "freezgram.miniAppAutoRecording";

void BuildLogo(SectionBuilder &builder) {
	builder.add([](const WidgetContext &ctx) -> SectionBuilder::WidgetToAdd {
		auto logo = object_ptr<Ui::RpWidget>(ctx.container);
		const auto logoRaw = logo.data();
		logoRaw->resize(
			QSize(st::settingsCloudPasswordIconSize,
				st::settingsCloudPasswordIconSize));
		logoRaw->setNaturalWidth(st::settingsCloudPasswordIconSize);
		logoRaw->paintRequest(
		) | rpl::on_next([=] {
			auto p = QPainter(logoRaw);
			const auto image = AyuAssets::currentAppLogoPad();
			if (!image.isNull()) {
				const auto size = st::settingsCloudPasswordIconSize;
				const auto scaled = image.scaled(
					size * style::DevicePixelRatio(),
					size * style::DevicePixelRatio(),
					Qt::KeepAspectRatio,
					Qt::SmoothTransformation);
				p.drawImage(QRect(0, 0, size, size), scaled);
			}
		}, logoRaw->lifetime());
		return { .widget = std::move(logo), .align = style::al_top };
	});
}

void BuildVersionInfo(SectionBuilder &builder) {
	builder.add([](const WidgetContext &ctx) -> SectionBuilder::WidgetToAdd {
		return {
			.widget = object_ptr<Ui::FlatLabel>(
				ctx.container,
				rpl::single(
					AppName.utf16() + u" v"_q
					+ QString::fromLatin1(FreezGramVersionStr)),
				st::boxTitle),
			.align = style::al_top,
		};
	});

	builder.addSkip();

	builder.add([](const WidgetContext &ctx) -> SectionBuilder::WidgetToAdd {
		return {
			.widget = object_ptr<Ui::FlatLabel>(
				ctx.container,
				tr::ayu_SettingsDescription(),
				st::centeredBoxLabel),
			.align = style::al_top,
		};
	});
}

void BuildCategories(SectionBuilder &builder) {
	builder.addSkip();
	builder.addSkip();
	builder.addSkip();
	builder.addSkip();
	builder.addDivider();
	builder.addSkip();

	builder.addSubsectionTitle(tr::ayu_CategoriesHeader());

	builder.addSectionButton({
		.title = rpl::single(u"FreezGram"_q),
		.targetSection = AyuGhost::Id(),
		.icon = { &st::menuIconGroupReactions },
	});
	builder.addSectionButton({
		.title = tr::ayu_CategoryFilters(),
		.targetSection = AyuFilters::Id(),
		.icon = { &st::menuIconTagFilter },
	});
	builder.addSectionButton({
		.title = tr::ayu_CategoryGeneral(),
		.targetSection = AyuGeneral::Id(),
		.icon = { &st::menuIconShowAll },
	});
	builder.addSectionButton({
		.title = tr::ayu_CategoryAppearance(),
		.targetSection = AyuAppearance::Id(),
		.icon = { &st::menuIconPalette },
	});
	builder.addSectionButton({
		.title = tr::ayu_CategoryChats(),
		.targetSection = AyuChats::Id(),
		.icon = { &st::menuIconChatBubble },
	});
	builder.addSectionButton({
		.title = tr::ayu_CategoryOther(),
		.targetSection = AyuOther::Id(),
		.icon = { &st::menuIconFave },
	});
}

void BuildLinks(SectionBuilder &builder) {
	builder.addSkip();
	builder.addDivider();
	builder.addSkip();

	builder.addSubsectionTitle(tr::ayu_LinksHeader());

	const auto controller = builder.controller();

	builder.addButton({
		.id = u"ayu/channel"_q,
		.title = tr::ayu_LinksChannel(),
		.icon = { &st::menuIconChannel },
		.label = rpl::single(u"@freezgram"_q),
		.onClick = [=] {
			controller->showPeerByLink(Window::PeerByLinkInfo{
				.usernameOrId = u"freezgram"_q,
			});
		},
	});
	builder.addButton({
		.id = u"freezgram/source"_q,
		.title = rpl::single(u"FreezGram Desktop"_q),
		.icon = { &st::menuIconLink },
		.label = rpl::single(u"GitHub"_q),
		.onClick = [=] {
			QDesktopServices::openUrl(u"https://github.com/cneqq/FreezGram-PC"_q);
		},
	});
	builder.addButton({
		.id = u"freezgram/android"_q,
		.title = rpl::single(u"FreezGram Android"_q),
		.icon = { &st::menuIconLink },
		.label = rpl::single(u"GitHub"_q),
		.onClick = [=] {
			QDesktopServices::openUrl(u"https://github.com/cneqq/freezgram"_q);
		},
	});

	builder.addSkip();
}

[[nodiscard]] QString SessionsText(QString russian, QString english) {
	return Lang::Id().startsWith(u"ru"_q) ? russian : english;
}

[[nodiscard]] QString SessionsDirectory() {
	return QDir(cWorkingDir()).absoluteFilePath(u"sessions"_q);
}

void ChooseSessionFile(not_null<Window::SessionController*> controller) {
	FileDialog::GetOpenPath(
		Core::App().getFileDialogParent(),
		SessionsText(u"Выбрать файл сессии"_q, u"Choose a session file"_q),
		u"Session files (*.session *.zip)"_q,
		crl::guard(controller, [=](FileDialog::OpenResult &&result) {
			if (result.paths.isEmpty()) {
				return;
			}
			const auto info = QFileInfo(result.paths.front());
			const auto path = info.absoluteFilePath();
			const auto extension = info.suffix().toLower();
			const auto valid = [&] {
				auto file = QFile(path);
				if (!info.isFile() || !file.open(QIODevice::ReadOnly)) {
					return false;
				}
				const auto header = file.read(16);
				return (extension == u"session"_q
					&& header == QByteArray("SQLite format 3", 16))
					|| (extension == u"zip"_q && header.startsWith("PK\x03\x04"));
			}();
			if (!valid) {
				controller->showToast(SessionsText(
					u"Не удалось распознать формат файла"_q,
					u"Could not recognize the file format"_q));
				return;
			}
			const auto directory = SessionsDirectory();
			const auto destination = QDir(directory).filePath(info.fileName());
			if (QFileInfo::exists(destination)) {
				controller->showToast(SessionsText(
					u"В папке sessions уже есть файл с таким именем"_q,
					u"A file with this name already exists in sessions"_q));
				return;
			}
			const auto done = crl::guard(controller, [=](bool copied) {
				controller->showToast(copied
					? SessionsText(u"Файл скопирован в sessions"_q, u"File copied to sessions"_q)
					: SessionsText(u"Не удалось скопировать файл"_q, u"Could not copy the file"_q));
			});
			crl::async([=] {
				const auto copied = QDir().mkpath(directory)
					&& QFile::copy(path, destination);
				crl::on_main([=] { done(copied); });
			});
		}));
}

void OpenSessionConverter(
		not_null<Window::SessionController*> controller,
		QString mode = {}) {
	const auto arguments = QStringList{
		SessionsDirectory(),
		QCoreApplication::applicationFilePath(),
		std::move(mode),
	};
#ifdef Q_OS_WIN
	const auto tools = QDir(QCoreApplication::applicationDirPath())
		.filePath(u"session-tools"_q);
	const auto helper = QDir(tools).filePath(u"session_tools.py"_q);
	const auto python = QDir(tools).filePath(u"pythonw.exe"_q);
	if (QFileInfo::exists(helper) && QFileInfo::exists(python)
		&& QProcess::startDetached(
			python,
			QStringList{ u"-I"_q, u"-B"_q, helper } + arguments,
			tools)) {
		return;
	}
	controller->showToast(SessionsText(
		u"Распакуйте папку session-tools рядом с FreezGram.exe"_q,
		u"Extract session-tools next to FreezGram.exe"_q));
#else
	auto script = QFile(u":/gui/ayu/session_tools.py"_q);
	if (!script.open(QIODevice::ReadOnly)) {
		controller->showToast(SessionsText(
			u"Не удалось открыть помощник сессий"_q,
			u"Could not open the session helper"_q));
		return;
	}
	const auto runtimeArgs = QStringList{
		u"-E"_q,
		u"-P"_q,
		u"-c"_q,
		QString::fromUtf8(script.readAll()),
	} + arguments;
	const auto python = QStandardPaths::findExecutable(u"python3"_q);
	if (!python.isEmpty() && QProcess::startDetached(python, runtimeArgs)) {
		return;
	}
	controller->showToast(SessionsText(
		u"Установите Python 3.11+ с Tkinter для инструментов сессий"_q,
		u"Install Python 3.11+ with Tkinter to use the session tools"_q));
#endif
}

const auto kToolsMeta = BuildHelper({
	.id = FreezGramTools::Id(),
	.parentId = AyuMain::Id(),
	.title = u"FreezGram tools"_q,
	.icon = &st::menuIconDevices,
}, [](SectionBuilder &builder) {
	builder.addSkip();
	builder.addButton({
		.id = u"freezgram/tools/ai"_q,
		.title = rpl::single(u"FreezGram AI"_q),
		.icon = { &st::menuIconChatBubble },
		.onClick = [] { FreezGramAI::ShowSettings(); },
	});
	builder.addSectionButton({
		.title = FreezGramSessionsTitle(),
		.targetSection = FreezGramSessions::Id(),
		.icon = { &st::menuIconDevices },
	});
	auto ayu = AyuBuilder::AyuSectionBuilder(builder);
	ayu.addToggle({
		.id = u"freezgram/tools/miniAppInspector"_q,
		.title = rpl::single(SessionsText(
			u"Инспектор мини-приложений (F12)"_q,
			u"Mini App inspector (F12)"_q)),
		.getter = [] {
			return MiniAppInspectorEnabled();
		},
		.setter = [](bool enabled) {
			Core::App().settings().writePref<bool>(kMiniAppInspectorPref, enabled);
		},
	});
#ifdef Q_OS_WIN
	ayu.addToggle({
		.id = u"freezgram/tools/miniAppAutoRecording"_q,
		.title = rpl::single(SessionsText(
			u"Автоматически записывать мини аппки"_q,
			u"Record mini apps on launch"_q)),
		.getter = [] { return MiniAppAutoRecordingEnabled(); },
		.setter = [](bool enabled) {
			Core::App().settings().writePref<bool>(kMiniAppAutoRecordingPref, enabled);
		},
	});
#endif
	builder.addSkip();
});

const auto kSessionsMeta = BuildHelper({
	.id = FreezGramSessions::Id(),
	.parentId = FreezGramTools::Id(),
	.title = u"Session tools"_q,
	.icon = &st::menuIconDevices,
}, [](SectionBuilder &builder) {
	const auto controller = builder.controller();
	builder.addSkip();
	builder.addSubsectionTitle(rpl::single(SessionsText(
		u"Аккаунты FreezGram"_q,
		u"FreezGram accounts"_q)));
	for (const auto account : Core::App().domain().orderedAccounts()) {
		const auto session = account->maybeSession();
		if (!session) {
			continue;
		}
		const auto user = session->user();
		const auto sessionId = session->uniqueId();
		const auto current = session == &controller->session();
		builder.addButton({
			.title = rpl::single(user->name()),
			.icon = { &st::menuIconAddAccount },
			.label = current
				? rpl::single(SessionsText(u"Текущий"_q, u"Current"_q))
				: rpl::single(QString()),
			.onClick = [=] {
				auto &domain = Core::App().domain();
				for (const auto candidate : domain.orderedAccounts()) {
					const auto candidateSession = candidate->maybeSession();
					if (candidateSession && candidateSession->uniqueId() == sessionId) {
						domain.activate(candidate);
						break;
					}
				}
			},
		});
	}
	builder.addSkip();
	builder.addButton({
		.id = u"freezgram/sessions/savedAccounts"_q,
		.title = rpl::single(SessionsText(
			u"Открыть сохранённый аккаунт"_q,
			u"Open a saved account"_q)),
		.icon = { &st::menuIconDevices },
		.onClick = [=] { OpenSessionConverter(controller, u"accounts"_q); },
	});
	builder.addButton({
		.id = u"freezgram/sessions/quickActions"_q,
		.title = rpl::single(SessionsText(
			u"Быстрые кнопки"_q,
			u"Quick actions"_q)),
		.icon = { &st::menuIconDevices },
		.onClick = [=] { OpenSessionConverter(controller, u"quick"_q); },
	});
	builder.addButton({
		.id = u"freezgram/sessions/conversion"_q,
		.title = rpl::single(SessionsText(
			u"Конвертация, проверка и создание сессий"_q,
			u"Convert, check and create sessions"_q)),
		.icon = { &st::menuIconDevices },
		.onClick = [=] { OpenSessionConverter(controller); },
	});
	builder.addButton({
		.id = u"freezgram/sessions/copy"_q,
		.title = rpl::single(SessionsText(
			u"Скопировать файл в sessions"_q,
			u"Copy file to sessions"_q)),
		.icon = { &st::menuIconAddToFolder },
		.onClick = [=] { ChooseSessionFile(controller); },
	});
	builder.addButton({
		.id = u"freezgram/sessions/folder"_q,
		.title = rpl::single(SessionsText(
			u"Открыть папку sessions"_q,
			u"Open sessions folder"_q)),
		.icon = { &st::menuIconShowInFolder },
		.onClick = [=] {
			const auto directory = SessionsDirectory();
			if (!QDir().mkpath(directory)
				|| !QDesktopServices::openUrl(QUrl::fromLocalFile(directory))) {
				controller->showToast(SessionsText(
					u"Не удалось открыть папку sessions"_q,
					u"Could not open the sessions folder"_q));
			}
		},
	});
	if (Core::App().domain().accounts().size()
		< Core::App().domain().maxAccounts()) {
		builder.addButton({
			.id = u"freezgram/sessions/signIn"_q,
			.title = tr::lng_menu_add_account(),
			.icon = { &st::menuIconAddAccount },
			.onClick = [=] {
				Core::App().setActivePrimaryWindow(&controller->window());
				Core::App().domain().addActivated(MTP::Environment{});
			},
		});
	}
	const auto showOther = builder.showOther();
	builder.addButton({
		.id = u"freezgram/sessions/devices"_q,
		.title = rpl::single(SessionsText(
			u"Активные сессии Telegram"_q,
			u"Active Telegram sessions"_q)),
		.icon = { &st::menuIconDevices },
		.onClick = [=] { showOther(SessionsId()); },
	});
	builder.addSkip();
});

const auto kMeta = BuildHelper({
	.id = AyuMain::Id(),
	.parentId = MainId(),
	.title = &tr::ayu_AyuPreferences,
	.icon = &st::menuIconPremium,
}, [](SectionBuilder &builder) {
	BuildLogo(builder);
	builder.addSkip();
	BuildVersionInfo(builder);
	BuildCategories(builder);
	BuildLinks(builder);
});

} // namespace

rpl::producer<QString> AyuMain::title() {
	return rpl::single(QString(""));
}

AyuMain::AyuMain(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller) {
	setupContent();
}

void AyuMain::setupContent() {
	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	build(content, kMeta.build);
	Ui::ResizeFitChild(this, content);
}

rpl::producer<QString> FreezGramToolsTitle() {
	return rpl::single(SessionsText(u"Инструменты FreezGram"_q, u"FreezGram tools"_q));
}

FreezGramTools::FreezGramTools(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller) {
	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	build(content, kToolsMeta.build);
	Ui::ResizeFitChild(this, content);
}

rpl::producer<QString> FreezGramTools::title() {
	return FreezGramToolsTitle();
}

rpl::producer<QString> FreezGramSessionsTitle() {
	return rpl::single(SessionsText(u"Инструменты сессий"_q, u"Session tools"_q));
}

FreezGramSessions::FreezGramSessions(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller) {
	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	build(content, kSessionsMeta.build);
	Ui::ResizeFitChild(this, content);
}

rpl::producer<QString> FreezGramSessions::title() {
	return FreezGramSessionsTitle();
}

Type AyuMainId() {
	return AyuMain::Id();
}

bool MiniAppInspectorEnabled() {
	return Core::App().settings().readPref<bool>(kMiniAppInspectorPref, true);
}

bool MiniAppAutoRecordingEnabled() {
	return Core::App().settings().readPref<bool>(kMiniAppAutoRecordingPref, false);
}

QString MiniAppRecordActionText() {
	return SessionsText(u"Открыть с записью"_q, u"Open with recording"_q);
}

} // namespace Settings
