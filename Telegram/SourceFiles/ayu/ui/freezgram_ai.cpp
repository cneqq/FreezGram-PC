#include "ayu/ui/freezgram_ai.h"

#include "api/api_editing.h"
#include "apiwrap.h"
#include "api/api_text_entities.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_media_types.h"
#include <QFile>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QInputDialog>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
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
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>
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

TextWithTags Marked(const QString &answer);

void ShowText(const QString &text) {
	auto dialog = new QDialog(QApplication::activeWindow());
	dialog->setAttribute(Qt::WA_DeleteOnClose);
	dialog->setWindowTitle(u"FreezGram AI"_q);
	auto layout = new QVBoxLayout(dialog);
	auto body = new QTextEdit(dialog);
	body->setReadOnly(true);
	const auto prefix = u"Ответ от ИИ\n"_q;
	if (text.startsWith(prefix)) {
		const auto marked = Marked(text.mid(prefix.size()));
		auto html = QString();
		auto from = 0;
		using Field = Ui::InputField;
		for (const auto &tag : marked.tags) {
			html += marked.text.mid(from, tag.offset - from).toHtmlEscaped();
			const auto name = (tag.id == Field::kTagBold) ? u"b"_q
				: (tag.id == Field::kTagItalic) ? u"i"_q
				: (tag.id == Field::kTagPre || tag.id == Field::kTagCode) ? u"code"_q
				: u"blockquote"_q;
			html += u"<"_q + name + u">"_q + marked.text.mid(tag.offset, tag.length).toHtmlEscaped()
				+ u"</"_q + name + u">"_q;
			from = tag.offset + tag.length;
		}
		html += marked.text.mid(from).toHtmlEscaped();
		body->setHtml(html.replace(u"\n"_q, u"<br>"_q));
	} else {
		body->setPlainText(text);
	}
	layout->addWidget(body);
	dialog->resize(480, 340);
	dialog->show();
}

TextWithTags Marked(const QString &answer) {
	const auto label = u"Ответ от ИИ"_q;
	auto result = TextWithTags{ label + '\n',
		{ { 0, int(label.size()), Ui::InputField::kTagBlockquote } } };
	using Field = Ui::InputField;
	static const auto pattern = QRegularExpression(
		uR"fg(```(?:[\w+.-]*\n)?([\s\S]+?)```|`([^`\n]+)`|\*\*([^*\n]+)\*\*|\*([^*\n]+)\*|(?m:^> ([^\n]+)))fg"_q);
	auto matches = pattern.globalMatch(answer);
	auto offset = qsizetype(0);
	while (matches.hasNext()) {
		const auto m = matches.next();
		result.text += answer.mid(offset, m.capturedStart() - offset);
		const auto group = m.lastCapturedIndex();
		auto content = m.captured(group);
		if (group == 1 && content.endsWith('\n')) {
			content.chop(1);
		}
		if (!content.isEmpty()) {
			result.tags.push_back({ int(result.text.size()), int(content.size()),
				(group == 1) ? Field::kTagPre
				: (group == 2) ? Field::kTagCode
				: (group == 3) ? Field::kTagBold
				: (group == 4) ? Field::kTagItalic
				: Field::kTagBlockquote });
			result.text += content;
		}
		offset = m.capturedEnd();
	}
	result.text += answer.mid(offset);
	return result;
}

constexpr auto kStats = "freezgram.ai.stats.v1";

QJsonObject Stats() {
	return QJsonDocument::fromJson(
		Core::App().settings().readPref<QByteArray>(kStats)).object();
}

void Record(const QJsonObject &usage, qint64 elapsed, bool ok, double inRate, double outRate) {
	auto stats = Stats();
	const auto add = [&](QString key, double value) {
		stats.insert(key, stats.value(key).toDouble() + value);
	};
	add(u"requests"_q, 1);
	if (ok && (!usage.contains("prompt_tokens") || !usage.contains("completion_tokens"))) {
		add(u"missing"_q, 1);
	}
	add(u"errors"_q, ok ? 0 : 1);
	add(u"elapsed"_q, elapsed);
	const auto input = usage.value("prompt_tokens").toDouble();
	const auto output = usage.value("completion_tokens").toDouble();
	add(u"tokens"_q, usage.value("total_tokens").toDouble(input + output));
	add(u"cost"_q, (input * inRate + output * outRate) / 1000000.);
	Core::App().settings().writePref<QByteArray>(kStats, QJsonDocument(stats).toJson(QJsonDocument::Compact));
}

class Job final : public QObject {
public:
	Job(Api::SendAction action, int mode, Fn<bool(const TextWithTags&)> draft)
	: _action(std::move(action))
	, _mode(mode)
	, _draft(std::move(draft)) {
		_action.clearDraft = false;
	}

	void start(QNetworkRequest request, QByteArray body, QWidget *anchor) {
		_clock.start();
		const auto config = Config();
		const auto inRate = config.value("inRate").toDouble();
		const auto outRate = config.value("outRate").toDouble();
		if (anchor) {
			auto badge = new QLabel(anchor->window());
			_badge = badge;
			badge->setAttribute(Qt::WA_TransparentForMouseEvents);
			badge->setStyleSheet(u"background:#267bbd;color:white;border-radius:9px;padding:4px 10px;"_q);
			auto timer = new QTimer(this);
			const auto field = QPointer<QWidget>(anchor);
			const auto update = [=] {
				if (!_badge || !field || !field->isVisible() || field->window() != _badge->parentWidget()) {
					if (_badge) _badge->hide();
					return;
				}
				_badge->setText(u"ИИ думает%1 · %2 с"_q.arg(QString(int(_clock.elapsed() / 500 % 4), QChar(46))).arg(_clock.elapsed() / 1000));
				_badge->adjustSize();
				_badge->move(field->mapTo(field->window(), QPoint(0, -_badge->height() - 4)));
				_badge->show();
				_badge->raise();
			};
			QObject::connect(timer, &QTimer::timeout, this, update);
			timer->start(500);
			update();
		}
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
			if (_done || !_session) {
				deleteLater();
				return;
			}
			const auto json = QJsonDocument::fromJson(reply->readAll()).object();
			const auto choices = json.value("choices").toArray();
			if (reply->error() == QNetworkReply::NoError && !choices.isEmpty()) {
				_answer = choices.first().toObject().value("message")
					.toObject().value("content").toString().trimmed();
			}
			Record(json.value("usage").toObject(), _clock.elapsed(), !_answer.isEmpty(), inRate, outRate);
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
				Record({}, _clock.elapsed(), false, inRate, outRate);
				_answer = u"Время ожидания истекло."_q;
				if (_mode != Replace) {
					ShowText(_answer);
				}
			}
			_failed = !_sent;
			finish();
		});
	}

	~Job() override {
		delete _badge.data();
	}

private:
	QPointer<QLabel> _badge;
	QElapsedTimer _clock;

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
			ShowText(u"Ответ от ИИ\n"_q + _answer);
			if (_mode != Replace || !_sent) {
				return;
			}
		} else if (_mode == Draft) {
			if (!_draft(result)) {
				ShowText(u"Ответ от ИИ\n"_q + _answer);
			}
			return;
		}
		auto &session = _action.history->session();
		const auto fallback = [text = u"Ответ от ИИ\n"_q + _answer] { ShowText(text); };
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
	auto profiles = new QComboBox(box);
	auto instructions = config.value("instructions").toObject();
	const auto selected = config.value("profile").toString(u"Основная"_q);
	instructions.insert(selected, config.value("instruction").toString());
	profiles->addItems(instructions.keys());
	profiles->setCurrentText(selected);
	auto add = new QPushButton(u"Добавить"_q, box);
	auto remove = new QPushButton(u"Удалить"_q, box);
	auto row = new QHBoxLayout();
	row->addWidget(profiles, 1);
	row->addWidget(add);
	row->addWidget(remove);
	form->addRow(u"Профиль"_q, row);
	auto instruction = new QPlainTextEdit(config.value("instruction").toString(), box);
	instruction->setMaximumHeight(85);
	for (auto i = 0; i < profiles->count(); ++i) {
		profiles->setItemData(i, instructions.value(profiles->itemText(i)).toString());
	}
	QObject::connect(instruction, &QPlainTextEdit::textChanged, box, [=] {
		profiles->setItemData(profiles->currentIndex(), instruction->toPlainText());
	});
	QObject::connect(profiles, &QComboBox::currentIndexChanged, box, [=](int index) {
		instruction->setPlainText(profiles->itemData(index).toString());
	});
	QObject::connect(add, &QPushButton::clicked, box, [=] {
		const auto name = QInputDialog::getText(box, u"FreezGram AI"_q, u"Название профиля"_q).trimmed();
		if (!name.isEmpty() && profiles->findText(name) < 0) {
			profiles->addItem(name);
			profiles->setCurrentText(name);
		}
	});
	QObject::connect(remove, &QPushButton::clicked, box, [=] {
		if (profiles->count() > 1) profiles->removeItem(profiles->currentIndex());
	});
	instruction->setPlaceholderText(u"Инструкция для каждого вопроса"_q);
	form->addRow(u"Инструкция"_q, instruction);
	const auto rate = [&](QString key) {
		auto field = new QDoubleSpinBox(box);
		field->setDecimals(4);
		field->setRange(0, 100000);
		field->setValue(config.value(key).toDouble());
		return field;
	};
	auto inRate = rate(u"inRate"_q);
	auto outRate = rate(u"outRate"_q);
	auto rates = new QHBoxLayout();
	rates->addWidget(inRate);
	rates->addWidget(outRate);
	form->addRow(u"$/млн · вход / выход"_q, rates);
	auto stats = new QPushButton(u"Статистика запросов"_q, box);
	form->addRow(stats);
	QObject::connect(stats, &QPushButton::clicked, box, [=] {
		const auto data = Stats();
		const auto n = data.value("requests").toInt();
		QMessageBox::information(box, u"FreezGram AI"_q,
			u"Запросов: %1 · ошибок: %2\nСреднее время: %3 с\nТокенов: %4\nБез разбивки токенов: %5\nОценка по заданным тарифам: $%6"_q
				.arg(n).arg(data.value("errors").toInt())
				.arg(n ? data.value("elapsed").toDouble() / (1000. * n) : 0., 0, 'f', 1)
				.arg(data.value("tokens").toDouble(), 0, 'f', 0).arg(data.value("missing").toInt())
				.arg(data.value("cost").toDouble(), 0, 'f', 6));
	});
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
		auto saved = QJsonObject();
		for (auto i = 0; i < profiles->count(); ++i) {
			saved.insert(profiles->itemText(i), profiles->itemData(i).toString());
		}
		Core::App().settings().writePref<QByteArray>(kPreference, QJsonDocument(QJsonObject{
			{ "instructions", saved }, { "profile", profiles->currentText() },
			{ "inRate", inRate->value() }, { "outRate", outRate->value() },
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

bool Enabled() {
	return Config().value("enabled").toBool();
}

void AskSelection(not_null<History*> history, QString selection) {
	if (selection.trimmed().isEmpty() || !Enabled()) return;
	auto box = new QDialog(QApplication::activeWindow());
	box->setAttribute(Qt::WA_DeleteOnClose);
	box->setWindowTitle(u"FreezGram AI · Только мне"_q);
	auto layout = new QVBoxLayout(box);
	auto prompt = new QComboBox(box);
	prompt->setEditable(true);
	prompt->addItems({ u"Объясни текст"_q, u"Переведи на русский"_q, u"Перепиши яснее"_q, u"Исправь ошибки"_q });
	layout->addWidget(prompt);
	auto preview = new QPlainTextEdit(selection, box);
	preview->setReadOnly(true);
	layout->addWidget(preview);
	const auto server = Config().value("server").toString();
	auto ask = new QPushButton(u"Отправить на %1"_q.arg(Endpoint(server).host()), box);
	layout->addWidget(ask);
	const auto weak = base::make_weak(&history->session());
	QObject::connect(ask, &QPushButton::clicked, box, [=] {
		const auto config = Config();
		if (weak && config.value("server").toString() == server && !prompt->currentText().trimmed().isEmpty()) {
			HandleCommand(Api::SendAction(history), config.value("command").toString() + ' ' + prompt->currentText(),
				[] {}, [](const TextWithTags &) { return false; }, preview, selection);
			ask->setEnabled(false);
		}
	});
	box->resize(440, 290);
	box->show();
}

bool HandleCommand(
		Api::SendAction action,
		QString text,
		Fn<void()> clear,
		Fn<bool(const TextWithTags&)> draft,
		QWidget *anchor,
		QString selection) {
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
	if (selection.isEmpty() && prefix.hasMatch()) {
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
	if (!selection.isEmpty()) {
		prompt += u"Выделенный текст:\n"_q + selection + u"\n\n"_q;
	}
	if (!context.isEmpty()) {
		prompt += u"Переписка (для справки):\n"_q + context.join('\n') + u"\n\n"_q;
	}
	if (replyId && (replyId.msg != topic || !action.replyTo.quote.text.isEmpty())) {
		const auto item = session.data().message(replyId);
		auto quoted = !action.replyTo.quote.text.isEmpty()
			? action.replyTo.quote.text
			: item ? item->originalText().text : QString();
		const auto document = item && item->media() ? item->media()->document() : nullptr;
		if (document && action.replyTo.quote.text.isEmpty()) {
			const auto name = document->filename();
			const auto ext = QFileInfo(name).suffix().toLower();
			static const auto allowed = u"txt md log json csv xml yaml yml cpp cc c h hpp py js ts rs go java kt css html sql sh"_q.split(' ');
			if (allowed.contains(ext)) {
				constexpr auto limit = 64 * 1024;
				if (item->forbidsForward() || document->size > limit || document->size <= 0) {
					ShowText(u"Нужен доступный для копирования файл UTF-8 до 64 КиБ."_q);
					return true;
				}
				const auto media = document->activeMediaView();
				auto bytes = media ? media->bytes() : QByteArray();
				if (bytes.isEmpty()) {
					auto file = QFile(document->filepath(true));
					if (file.open(QIODevice::ReadOnly)) bytes = file.read(limit + 1);
				}
				if (bytes.size() != document->size || bytes.contains(char(0)) || !bytes.isValidUtf8()) {
					ShowText(u"Сначала скачайте текстовый файл в кодировке UTF-8."_q);
					return true;
				}
				const auto weak = base::make_weak(&session);
				const auto field = QPointer<QWidget>(anchor);
				auto confirm = QMessageBox(QMessageBox::Question, u"FreezGram AI"_q, {},
					QMessageBox::Yes | QMessageBox::No, QApplication::activeWindow());
				confirm.setTextFormat(Qt::PlainText);
				confirm.setDefaultButton(QMessageBox::No);
				confirm.setDetailedText(QString::fromUtf8(bytes));
				confirm.setText(u"Передать файл %1 целиком на %2? Проверьте, нет ли в нём ключей или личных данных."_q
					.arg(name, Endpoint(config.value("server").toString()).host()));
				if (confirm.exec() != QMessageBox::Yes || !weak || !field) return true;
				quoted += u"\nФайл "_q + name + u":\n"_q + QString::fromUtf8(bytes);
			}
		}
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
	const auto mode = selection.isEmpty() ? config.value("mode").toInt() : int(Local);
	auto job = new Job(std::move(action), mode, std::move(draft));
	clear();
	job->start(Request(url, config.value("key").toString()), body, anchor);
	return true;
}

}
