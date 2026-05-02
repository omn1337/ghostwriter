/*
 * SPDX-FileCopyrightText: 2026 ghostwriter contributors
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "thesaurusdialog.h"

#include "settings/appsettings.h"

#include <QAbstractItemView>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTextCursor>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>
#include <QVariant>

#include <QLoggingCategory>
#include <QTextStream>

Q_LOGGING_CATEGORY(lcThesaurus, "ghostwriter.thesaurus")

namespace ghostwriter
{
namespace
{
bool thesaurusDiagEnvEnabled()
{
    const QByteArray v = qgetenv("GHOSTWRITER_THESAURUS_LOG");
    return !v.isEmpty() && v != "0" && v != "false";
}

void thesaurusDiagLine(const QString &line)
{
    qCInfo(lcThesaurus) << line;
    if (thesaurusDiagEnvEnabled()) {
        QTextStream err(stderr);
        err << QStringLiteral("[ghostwriter thesaurus] ") << line << Qt::endl;
    }
}

void thesaurusDiagBodyExcerpt(const QByteArray &body)
{
    if (!thesaurusDiagEnvEnabled()) {
        return;
    }
    const QString excerpt = QString::fromUtf8(body.left(4000));
    QTextStream err(stderr);
    err << QStringLiteral("[ghostwriter thesaurus] body excerpt (UTF-8, max 4000 bytes):\n") << excerpt << Qt::endl;
}

QString jsonValueKind(const QJsonValue &v)
{
    switch (v.type()) {
    case QJsonValue::Null:
        return QStringLiteral("null");
    case QJsonValue::Bool:
        return QStringLiteral("bool");
    case QJsonValue::Double:
        return QStringLiteral("double");
    case QJsonValue::String:
        return QStringLiteral("string");
    case QJsonValue::Array:
        return QStringLiteral("array");
    case QJsonValue::Object:
        return QStringLiteral("object");
    case QJsonValue::Undefined:
    default:
        return QStringLiteral("undefined");
    }
}

QString cleanLookupWord(QString w)
{
    w = w.trimmed();
    w.remove(QChar(0xFEFF));
    const QLatin1String edgePunct(".,;:!?\"'()[]{}*`_/\\");
    while (!w.isEmpty() && edgePunct.contains(w.front())) {
        w.remove(0, 1);
    }
    while (!w.isEmpty() && edgePunct.contains(w.back())) {
        w.chop(1);
    }
    return w.trimmed();
}

QJsonObject jsonObjectFromThesaurusResponse(const QJsonDocument &doc)
{
    if (doc.isObject()) {
        return doc.object();
    }
    if (doc.isArray() && !doc.array().isEmpty() && doc.array().first().isObject()) {
        return doc.array().first().toObject();
    }
    return {};
}
}

class ThesaurusDialogPrivate : public QObject
{
    Q_OBJECT
    Q_DECLARE_PUBLIC(ThesaurusDialog)

public:
    ThesaurusDialogPrivate(ThesaurusDialog *q, QPlainTextEdit *ed, QString word)
        : q_ptr(q)
        , editor(ed)
        , lookupWord(cleanLookupWord(word))
    {
        QTextCursor c = editor->textCursor();
        selStart = c.selectionStart();
        selEnd = c.selectionEnd();
    }

    ThesaurusDialog *q_ptr;
    QPlainTextEdit *editor;
    QString lookupWord;
    int selStart = 0;
    int selEnd = 0;

    QNetworkAccessManager *nam = nullptr;
    QNetworkReply *reply = nullptr;

    QLabel *statusLabel = nullptr;
    QListWidget *synonymList = nullptr;
    QListWidget *antonymList = nullptr;
    QPushButton *replaceButton = nullptr;

    void startRequest();
    void onFinished();
    void populateLists(const QJsonObject &obj);
    void replaceWithCurrent();

private:
    static QStringList stringsFromJsonArray(const QJsonArray &arr);
};

QStringList ThesaurusDialogPrivate::stringsFromJsonArray(const QJsonArray &arr)
{
    QStringList out;
    out.reserve(arr.size());
    for (const auto &v : arr) {
        if (v.isString()) {
            out.append(v.toString());
        } else if (!v.isNull() && !v.isUndefined()) {
            const QString s = v.toVariant().toString();
            if (!s.isEmpty()) {
                out.append(s);
            }
        }
    }
    return out;
}

ThesaurusDialog::ThesaurusDialog(QPlainTextEdit *editor, const QString &lookupWord, QWidget *parent)
    : QDialog(parent)
    , d_ptr(new ThesaurusDialogPrivate(this, editor, lookupWord))
{
    Q_D(ThesaurusDialog);

    setWindowTitle(tr("Thesaurus — %1").arg(d->lookupWord));
    setModal(true);

    d->statusLabel = new QLabel(tr("Loading…"));

    auto *synLabel = new QLabel(tr("Synonyms"));
    d->synonymList = new QListWidget();
    d->synonymList->setSelectionMode(QAbstractItemView::SingleSelection);

    auto *antLabel = new QLabel(tr("Antonyms"));
    d->antonymList = new QListWidget();
    d->antonymList->setSelectionMode(QAbstractItemView::SingleSelection);

    auto *listsRow = new QHBoxLayout();
    auto *synCol = new QVBoxLayout();
    synCol->addWidget(synLabel);
    synCol->addWidget(d->synonymList);
    auto *antCol = new QVBoxLayout();
    antCol->addWidget(antLabel);
    antCol->addWidget(d->antonymList);
    listsRow->addLayout(synCol);
    listsRow->addLayout(antCol);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    d->replaceButton = new QPushButton(tr("&Replace selection"));
    d->replaceButton->setEnabled(false);
    buttons->addButton(d->replaceButton, QDialogButtonBox::ActionRole);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(d->statusLabel);
    layout->addLayout(listsRow);
    layout->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::rejected, this, &ThesaurusDialog::reject);

    connect(d->replaceButton, &QPushButton::clicked, this, [d]() {
        d->replaceWithCurrent();
    });

    connect(d->synonymList, &QListWidget::itemDoubleClicked, this, [d](QListWidgetItem *) {
        d->replaceWithCurrent();
    });
    connect(d->antonymList, &QListWidget::itemDoubleClicked, this, [d](QListWidgetItem *) {
        d->replaceWithCurrent();
    });

    auto syncReplace = [d]() {
        const bool hasSel = (d->synonymList->currentItem() != nullptr) || (d->antonymList->currentItem() != nullptr);
        d->replaceButton->setEnabled(hasSel);
    };
    connect(d->synonymList, &QListWidget::currentItemChanged, this, [d, syncReplace](QListWidgetItem *) {
        if (d->synonymList->currentItem()) {
            d->antonymList->clearSelection();
        }
        syncReplace();
    });
    connect(d->antonymList, &QListWidget::currentItemChanged, this, [d, syncReplace](QListWidgetItem *) {
        if (d->antonymList->currentItem()) {
            d->synonymList->clearSelection();
        }
        syncReplace();
    });

    resize(520, 420);

    if (d->lookupWord.isEmpty()) {
        d->statusLabel->setText(tr("Nothing left to look up after removing punctuation. Select a word."));
        return;
    }

    const QString apiKey = AppSettings::instance()->effectiveThesaurusApiKey();
    if (apiKey.isEmpty()) {
        d->statusLabel->setText(
            tr("No API key configured. Set it in Preferences → Thesaurus, or create a file:\n%1").arg(AppSettings::instance()->thesaurusApiKeyFilePath()));
        return;
    }

    d->nam = new QNetworkAccessManager(this);
    d->startRequest();
}

ThesaurusDialog::~ThesaurusDialog()
{
    Q_D(ThesaurusDialog);
    if (d->reply) {
        d->reply->abort();
        d->reply->deleteLater();
        d->reply = nullptr;
    }
}

void ThesaurusDialogPrivate::startRequest()
{
    QUrl url(QStringLiteral("https://api.api-ninjas.com/v1/thesaurus"));
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("word"), lookupWord);
    url.setQuery(query);

    thesaurusDiagLine(QStringLiteral("request GET %1").arg(url.toString(QUrl::RemovePassword)));

    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("ghostwriter-thesaurus/1.0"));
    req.setRawHeader("X-Api-Key", AppSettings::instance()->effectiveThesaurusApiKey().toUtf8());

    reply = nam->get(req);
    connect(reply, &QNetworkReply::finished, q_ptr, [this]() {
        onFinished();
    });
}

void ThesaurusDialogPrivate::onFinished()
{
    if (!reply) {
        return;
    }

    reply->deleteLater();
    QNetworkReply *r = reply;
    reply = nullptr;

    const int httpStatus = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QString contentType = QString::fromUtf8(r->rawHeader("Content-Type"));

    if (r->error() != QNetworkReply::NoError) {
        thesaurusDiagLine(QStringLiteral("network error code=%1 http=%2 msg=%3").arg(r->error()).arg(httpStatus).arg(r->errorString()));
        statusLabel->setText(tr("Request failed: %1").arg(r->errorString()));
        return;
    }

    const QByteArray body = r->readAll();

    thesaurusDiagLine(
        QStringLiteral("response http=%1 content-type=%2 bodyBytes=%3 word=%4").arg(httpStatus).arg(contentType).arg(body.size()).arg(lookupWord));
    thesaurusDiagBodyExcerpt(body);

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(body, &err);

    if (err.error != QJsonParseError::NoError) {
        thesaurusDiagLine(QStringLiteral("JSON parse error offset=%1: %2").arg(err.offset).arg(err.errorString()));
        if (httpStatus >= 400) {
            statusLabel->setText(tr("HTTP error %1: %2").arg(httpStatus).arg(QString::fromUtf8(body).left(300)));
        } else {
            statusLabel->setText(tr("Invalid response from server."));
        }
        return;
    }

    if (doc.isArray()) {
        thesaurusDiagLine(QStringLiteral("JSON root is array, size=%1").arg(doc.array().size()));
    } else if (doc.isObject()) {
        thesaurusDiagLine(QStringLiteral("JSON root is object"));
    } else {
        thesaurusDiagLine(QStringLiteral("JSON root is neither object nor array"));
    }

    const QJsonObject obj = jsonObjectFromThesaurusResponse(doc);

    if (obj.isEmpty()) {
        thesaurusDiagLine(QStringLiteral("parsed object empty — unexpected shape"));
        statusLabel->setText(tr("Unexpected response from server."));
        return;
    }

    const QStringList keys = obj.keys();
    thesaurusDiagLine(QStringLiteral("JSON keys: %1").arg(keys.join(QLatin1Char(','))));

    if (obj.contains(QStringLiteral("error"))) {
        const QString apiErr = obj.value(QStringLiteral("error")).toString();
        thesaurusDiagLine(QStringLiteral("API error field: %1").arg(apiErr));
        statusLabel->setText(apiErr);
        return;
    }

    if (httpStatus >= 400) {
        thesaurusDiagLine(QStringLiteral("HTTP status indicates failure with no error field"));
        statusLabel->setText(tr("Request failed (HTTP %1).").arg(httpStatus));
        return;
    }

    const QJsonValue synVal = obj.value(QStringLiteral("synonyms"));
    const QJsonValue antVal = obj.value(QStringLiteral("antonyms"));
    if (!synVal.isUndefined() && !synVal.isArray()) {
        thesaurusDiagLine(QStringLiteral("'synonyms' is %1, not array").arg(jsonValueKind(synVal)));
    }
    if (!antVal.isUndefined() && !antVal.isArray()) {
        thesaurusDiagLine(QStringLiteral("'antonyms' is %1, not array").arg(jsonValueKind(antVal)));
    }
    if (synVal.isArray()) {
        thesaurusDiagLine(QStringLiteral("synonyms array raw size=%1").arg(synVal.toArray().size()));
    }
    if (antVal.isArray()) {
        thesaurusDiagLine(QStringLiteral("antonyms array raw size=%1").arg(antVal.toArray().size()));
    }

    populateLists(obj);
}

void ThesaurusDialogPrivate::populateLists(const QJsonObject &obj)
{
    const QJsonArray synArr = obj.value(QStringLiteral("synonyms")).toArray();
    const QJsonArray antArr = obj.value(QStringLiteral("antonyms")).toArray();
    const QStringList syns = stringsFromJsonArray(synArr);
    const QStringList ants = stringsFromJsonArray(antArr);

    thesaurusDiagLine(QStringLiteral("parsed string counts synonyms=%1 antonyms=%2 (from arrays size %3 / %4)")
                          .arg(syns.size())
                          .arg(ants.size())
                          .arg(synArr.size())
                          .arg(antArr.size()));

    if (synArr.size() > syns.size()) {
        int skipped = 0;
        QString firstBadKind;
        for (const QJsonValue &v : synArr) {
            if (!v.isString()) {
                ++skipped;
                if (firstBadKind.isEmpty()) {
                    firstBadKind = jsonValueKind(v);
                }
            }
        }
        if (skipped > 0) {
            thesaurusDiagLine(QStringLiteral("synonyms: skipped %1 non-string elements (e.g. %2)").arg(skipped).arg(firstBadKind));
        }
    }
    if (antArr.size() > ants.size()) {
        int skipped = 0;
        QString firstBadKind;
        for (const QJsonValue &v : antArr) {
            if (!v.isString()) {
                ++skipped;
                if (firstBadKind.isEmpty()) {
                    firstBadKind = jsonValueKind(v);
                }
            }
        }
        if (skipped > 0) {
            thesaurusDiagLine(QStringLiteral("antonyms: skipped %1 non-string elements (e.g. %2)").arg(skipped).arg(firstBadKind));
        }
    }

    synonymList->clear();
    antonymList->clear();

    for (const QString &s : syns) {
        synonymList->addItem(s);
    }
    for (const QString &s : ants) {
        antonymList->addItem(s);
    }

    const QString respWord = obj.value(QStringLiteral("word")).toString();
    if (!respWord.isEmpty()) {
        statusLabel->setText(tr("Results for \"%1\"").arg(respWord));
    } else {
        statusLabel->setText(tr("Results"));
    }

    if (syns.isEmpty() && ants.isEmpty()) {
        statusLabel->setText(tr("No synonyms or antonyms returned."));
    }
}

void ThesaurusDialogPrivate::replaceWithCurrent()
{
    QString chosen;
    if (synonymList->currentItem()) {
        chosen = synonymList->currentItem()->text();
    } else if (antonymList->currentItem()) {
        chosen = antonymList->currentItem()->text();
    }

    if (chosen.isEmpty()) {
        return;
    }

    QTextCursor c = editor->textCursor();
    c.setPosition(selStart);
    c.setPosition(selEnd, QTextCursor::KeepAnchor);
    if (c.selectedText().trimmed().isEmpty()) {
        QMessageBox::warning(q_ptr, ThesaurusDialog::tr("Thesaurus"), ThesaurusDialog::tr("The original selection is no longer available."));
        return;
    }

    c.insertText(chosen);
    q_ptr->accept();
}

#include "thesaurusdialog.moc"

} // namespace ghostwriter
