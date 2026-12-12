#include "ayu/ui/freezgram_ai.h"

#include "api/api_editing.h"
#include "apiwrap.h"
#include "base/weak_ptr.h"
#include "ui/text/text_utilities.h"
#include <QTextEdit>
#include "core/application.h"
#include "core/core_settings.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/view/history_view_element.h"
#include "main/main_session.h"
#include "ui/widgets/fields/input_field.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPlainTextEdit>
#include <QPointer>
#include <QVBoxLayout>
#include <QPushButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QTimer>

namespace FreezGramAI {
namespace {

constexpr auto kPreference = "freezgram.ai.v1";
enum Mode { Local, Draft, Send, Replace };

QJsonObject Config() {
	return QJsonDocument::fromJson(
		Core::App().settings().readPref<QByteArray>(kPreference)).object();
}

QUrl Endpoint(QString server) {
	auto url = QUrl(server.trimmed(), QUrl::StrictMode);
	if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
		|| url.hasQuery() || url.hasFragment()) {
		return {};
	}
	const auto local = url.host() == u"localhost"_q
		|| url.host() == u"127.0.0.1"_q || url.host() == u"::1"_q;
	if (url.scheme() != u"https"_q && !(local && url.scheme() == u"http"_q)) {
		return {};
	}
	auto path = url.path();
	while (path.endsWith('/')) {
		path.chop(1);
	}
	if (path.isEmpty()) {
		path = u"/v1"_q;
	}
	if (!path.endsWith(u"/chat/completions"_q)) {
		path += u"/chat/completions"_q;
	}
	url.setPath(path);
	return url;
}

QNetworkRequest Request(QUrl url, const QString &key) {
	auto request = QNetworkRequest(url);
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
		QNetworkRequest::ManualRedirectPolicy);
	request.setTransferTimeout(90000);
	request.setHeader(QNetworkRequest::ContentTypeHeader, u"application/json"_q);
	if (!key.isEmpty()) {
		request.setRawHeader("Authorization", QByteArray("Bearer ") + key.toUtf8());
	}
	return request;
}

void ShowText(const QString &text) {
	auto dialog = new QDialog(QApplication::activeWindow());
	dialog->setAttribute(Qt::WA_DeleteOnClose);
	dialog->setWindowTitle(u"FreezGram AI"_q);
	auto layout = new QVBoxLayout(dialog);
	auto body = new QTextEdit(dialog);
	body->setReadOnly(true);
	const auto prefix = u"Ответ от ИИ\n"_q;
	if (text.startsWith(prefix)) {
		body->setHtml(u"<blockquote><b>Ответ от ИИ</b></blockquote><pre>%1</pre>"_q
			.arg(text.mid(prefix.size()).toHtmlEscaped()));
	} else {
		body->setPlainText(text);
	}
	layout->addWidget(body);
	dialog->resize(480, 340);
	dialog->show();
}

TextWithTags Marked(const QString &answer) {
	const auto label = u"Ответ от ИИ"_q;
	return { label + '\n' + answer,
		{ { 0, int(label.size()), Ui::InputField::kTagBlockquote } } };
}

class Job final : public QObject {
public:
	Job(Api::SendAction action, int mode, Fn<bool(const TextWithTags&)> draft)
	: _action(std::move(action))
	, _mode(mode)
	, _draft(std::move(draft)) {
		_action.clearDraft = false;
	}

	void start(QNetworkRequest request, QByteArray body) {
		auto &session = _action.history->session();
		const auto guard = QPointer<Job>(this);
		_session = base::make_weak(&session);
		if (_mode == Replace) {
			const auto peerId = _action.history->peer->id;
			const auto id = session.data().nextLocalMessageId();
			session.data().itemIdChanged(
			) | rpl::on_next([=](const Data::Session::IdChange &change) {
				if (change.oldId == id && change.newId.peer == peerId) {
					_sent = change.newId;
					QTimer::singleShot(0, this, [=] { finish(); });
				}
			}, _lifetime);
			auto message = Api::MessageToSend(_action);
			message.textWithTags.text = u"ИИ думает"_q;
			session.api().sendMessage(std::move(message), id, [guard](bool sent) {
				if (guard && !sent) {
					guard->_failed = true;
					guard->finish();
				}
			}, true);
		}
		auto reply = _network.post(request, body);
		QObject::connect(reply, &QNetworkReply::finished, this, [=] {
			const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
			const auto choices = QJsonDocument::fromJson(reply->readAll())
				.object().value("choices").toArray();
			if (reply->error() == QNetworkReply::NoError && !choices.isEmpty()) {
				_answer = choices.first().toObject().value("message")
					.toObject().value("content").toString().trimmed();
			}
			if (_answer.isEmpty()) {
				_error = true;
				ShowText(status
					? u"Сервер ИИ не вернул ответ. HTTP %1"_q.arg(status)
					: u"Не удалось подключиться к серверу ИИ."_q);
				_answer = u"Не удалось получить ответ."_q;
			}
			finish();
		});
		QTimer::singleShot(120000, this, [=] {
			if (_answer.isEmpty()) {
				_error = true;
				_answer = u"Время ожидания истекло."_q;
				if (_mode != Replace) {
					ShowText(_answer);
				}
			}
			_failed = !_sent;
			finish();
		});
	}

private:
	void finish() {
		if (_done || _answer.isEmpty() || (_mode == Replace && !_sent && !_failed)) {
			return;
		}
		_done = true;
		deleteLater();
		if (!_session || (_error && _mode != Replace)) {
			return;
		}
		const auto result = Marked(_answer);
		if (_mode == Local || _failed || result.text.size() > 4096) {
			ShowText(result.text);
			if (_mode != Replace || !_sent) {
				return;
			}
		} else if (_mode == Draft) {
			if (!_draft(result)) {
				ShowText(result.text);
			}
			return;
		}
		auto &session = _action.history->session();
		const auto fallback = [text = result.text] { ShowText(text); };
		if (_mode == Replace) {
			const auto item = session.data().message(_sent);
			if (!item || item->originalText().text != u"ИИ думает"_q) {
				fallback();
				return;
			}
			const auto edited = result.text.size() > 4096
				? Marked(u"Ответ слишком длинный. Показан локально."_q)
				: result;
			Api::EditTextMessage(item, {
				edited.text,
				TextUtilities::ConvertTextTagsToEntities(edited.tags),
			}, { .removed = true }, {}, [](mtpRequestId) {},
				[=](const QString &, mtpRequestId) { fallback(); }, false);
		} else {
			auto message = Api::MessageToSend(_action);
			message.textWithTags = result;
			message.webPage.removed = true;
			session.api().sendMessage(std::move(message), std::nullopt, [=](bool ok) {
				if (!ok) {
					fallback();
				}
			}, true);
		}
	}

	base::weak_ptr<Main::Session> _session;
	Api::SendAction _action;
	int _mode;
	Fn<bool(const TextWithTags&)> _draft;
	QNetworkAccessManager _network;
	FullMsgId _sent;
	QString _answer;
	bool _error = false;
	bool _failed = false;
	bool _done = false;
	rpl::lifetime _lifetime;
};

}

void ShowSettings() {
	const auto config = Config();
	auto box = new QDialog(QApplication::activeWindow());
	box->setAttribute(Qt::WA_DeleteOnClose);
	box->setWindowTitle(u"FreezGram AI"_q);
	auto form = new QFormLayout(box);
	auto enabled = new QCheckBox(u"Включить FreezGram AI"_q, box);
	enabled->setChecked(config.value("enabled").toBool());
	form->addRow(enabled);
	auto server = new QLineEdit(config.value("server").toString(), box);
	server->setPlaceholderText(u"https://api.openai.com/v1"_q);
	form->addRow(u"Сервер"_q, server);
	auto key = new QLineEdit(config.value("key").toString(), box);
	key->setEchoMode(QLineEdit::Password);
	QObject::connect(server, &QLineEdit::textEdited, key, &QLineEdit::clear);
	form->addRow(u"API-ключ"_q, key);
	auto model = new QComboBox(box);
	model->setEditable(true);
	model->setEditText(config.value("model").toString());
	form->addRow(u"Модель"_q, model);
	auto test = new QPushButton(u"Проверить и загрузить модели"_q, box);
	form->addRow(test);
	auto network = new QNetworkAccessManager(box);
	QObject::connect(test, &QPushButton::clicked, box, [=] {
		auto url = Endpoint(server->text());
		if (url.isEmpty()) {
			QMessageBox::warning(box, u"FreezGram AI"_q, u"Укажите HTTPS-сервер или localhost."_q);
			return;
		}
		url.setPath(url.path().chopped(17) + u"/models"_q);
		auto reply = network->get(Request(url, key->text().trimmed()));
		test->setEnabled(false);
		QObject::connect(reply, &QNetworkReply::finished, box, [=] {
			reply->deleteLater();
			test->setEnabled(true);
			const auto list = QJsonDocument::fromJson(reply->readAll()).object().value("data").toArray();
			if (list.isEmpty()) {
				QMessageBox::warning(box, u"FreezGram AI"_q, u"Список моделей недоступен. Можно ввести модель вручную."_q);
				return;
			}
			const auto previous = model->currentText();
			model->clear();
			for (const auto entry : list) {
				model->addItem(entry.toObject().value("id").toString());
			}
			if (!previous.isEmpty()) {
				model->setEditText(previous);
			}
			model->showPopup();
		});
	});
	auto command = new QLineEdit(config.value("command").toString(u"/ai"_q), box);
	form->addRow(u"Команда"_q, command);
	auto mode = new QComboBox(box);
	mode->addItems({ u"Только мне"_q, u"В черновик"_q, u"Отправить в чат"_q,
		u"Отправить «ИИ думает» и заменить ответом"_q });
	mode->setCurrentIndex(config.value("mode").toInt());
	form->addRow(u"Ответ"_q, mode);
	auto limit = new QSpinBox(box);
	limit->setRange(1, 200);
	limit->setValue(config.value("limit").toInt(50));
	form->addRow(u"Лимит сообщений"_q, limit);
	auto instruction = new QPlainTextEdit(config.value("instruction").toString(), box);
	instruction->setPlaceholderText(u"Инструкция для каждого вопроса"_q);
	form->addRow(u"Инструкция"_q, instruction);
	auto hint = new QLabel(u"Вопрос, текст сообщения в ответе и выбранный контекст передаются указанному серверу. Пример: /ai 10 Подведи итог"_q, box);
	hint->setWordWrap(true);
	form->addRow(hint);
	auto buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, box);
	form->addRow(buttons);
	QObject::connect(buttons, &QDialogButtonBox::rejected, box, &QDialog::reject);
	QObject::connect(buttons, &QDialogButtonBox::accepted, box, [=] {
		const auto trigger = command->text().trimmed();
		if (enabled->isChecked() && (Endpoint(server->text()).isEmpty()
			|| model->currentText().trimmed().isEmpty()
			|| !QRegularExpression(u"^/[^\\s/]{1,32}$"_q).match(trigger).hasMatch())) {
			QMessageBox::warning(box, u"FreezGram AI"_q, u"Проверьте сервер, модель и команду вида /ai."_q);
			return;
		}
		Core::App().settings().writePref<QByteArray>(kPreference, QJsonDocument(QJsonObject{
			{ "enabled", enabled->isChecked() }, { "server", server->text().trimmed() },
			{ "key", key->text().trimmed() }, { "model", model->currentText().trimmed() },
			{ "command", trigger }, { "mode", mode->currentIndex() },
			{ "limit", limit->value() }, { "instruction", instruction->toPlainText() },
		}).toJson(QJsonDocument::Compact));
		box->accept();
	});
	box->resize(540, 460);
	box->show();
}

bool HandleCommand(
		Api::SendAction action,
		QString text,
		Fn<void()> clear,
		Fn<bool(const TextWithTags&)> draft) {
	text = text.trimmed();
	if (!text.startsWith('/')) {
		return false;
	}
	const auto config = Config();
	const auto trigger = config.value("command").toString();
	if (!config.value("enabled").toBool() || trigger.isEmpty()
		|| !text.startsWith(trigger)
		|| (text.size() > trigger.size() && !text.at(trigger.size()).isSpace())) {
		return false;
	}
	auto question = text.mid(trigger.size()).trimmed();
	const auto history = action.history;
	if (action.options.scheduled || history->peer->asSecretChat()
		|| action.replyTo.monoforumPeerId) {
		ShowText(u"Команда доступна в обычных чатах без отложенной отправки."_q);
		return true;
	}
	auto count = 0;
	const auto prefix = QRegularExpression(u"^([0-9]+)\\s+"_q).match(question);
	if (prefix.hasMatch()) {
		count = prefix.captured(1).toInt();
		if (count < 1 || count > config.value("limit").toInt(50)) {
			ShowText(u"Проверьте количество сообщений в настройках FreezGram AI."_q);
			return true;
		}
		question = question.mid(prefix.capturedEnd()).trimmed();
	}
	if (question.isEmpty()) {
		ShowText(trigger + u" вопрос\n"_q + trigger + u" 10 вопрос"_q);
		return true;
	}
	auto &session = history->session();
	const auto replyId = action.replyTo.messageId;
	const auto topic = action.replyTo.topicRootId;
	auto messages = QJsonArray();
	const auto instruction = config.value("instruction").toString().trimmed();
	if (!instruction.isEmpty()) {
		messages.append(QJsonObject{ { "role", "system" }, { "content", instruction } });
	}
	auto context = QStringList();
	if (count) {
		for (auto block = history->blocks.rbegin();
			block != history->blocks.rend() && context.size() < count; ++block) {
			const auto &views = (*block)->messages;
			for (auto view = views.rbegin();
				view != views.rend() && context.size() < count; ++view) {
				const auto item = (*view)->data();
				if (!item->isRegular() || item->isService()
					|| (topic && item->topicRootId() != topic && item->id != topic)) {
					continue;
				}
				const auto body = item->originalText().text.trimmed();
				if (!body.isEmpty()) {
					context.prepend(item->author()->name() + u": "_q + body);
				}
			}
		}
		if (context.size() < count || !history->loadedAtBottom()) {
			ShowText(u"Загрузите последние сообщения чата или уменьшите число. Доступно текстовых сообщений: %1."_q.arg(context.size()));
			return true;
		}
	}
	auto prompt = QString();
	if (!context.isEmpty()) {
		prompt += u"Переписка (для справки):\n"_q + context.join('\n') + u"\n\n"_q;
	}
	if (replyId && (replyId.msg != topic || !action.replyTo.quote.text.isEmpty())) {
		const auto item = session.data().message(replyId);
		const auto quoted = !action.replyTo.quote.text.isEmpty()
			? action.replyTo.quote.text
			: item ? item->originalText().text : QString();
		if (quoted.isEmpty()) {
			ShowText(u"В сообщении для ответа нет доступного текста."_q);
			return true;
		}
		prompt += u"Сообщение, на которое отвечаю:\n"_q + quoted + u"\n\n"_q;
	}
	prompt += question;
	messages.append(QJsonObject{ { "role", "user" }, { "content", prompt } });
	const auto body = QJsonDocument(QJsonObject{
		{ "model", config.value("model") },
		{ "messages", messages },
	}).toJson(QJsonDocument::Compact);
	const auto url = Endpoint(config.value("server").toString());
	if (url.isEmpty()) {
		ShowSettings();
		return true;
	}
	const auto mode = config.value("mode").toInt();
	auto job = new Job(std::move(action), mode, std::move(draft));
	clear();
	job->start(Request(url, config.value("key").toString()), body);
	return true;
}

}
