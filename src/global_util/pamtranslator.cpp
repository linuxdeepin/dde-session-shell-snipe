// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pamtranslator.h"
#include "public_func.h"
#include "dconfig_helper.h"

#include <QLocale>
#include <QFile>
#include <QXmlStreamReader>
#include <QDebug>

const QString serverTitle = "Server message:";
const QString serverTitle2 = "BAD PASSWORD:";

PamTranslator *PamTranslator::instance()
{
    static PamTranslator pt;
    return &pt;
}

PamTranslator::PamTranslator(QObject *parent)
    : QObject(parent)
    , m_local(QLocale::system().name())
{
    m_ADomainErrorDetailMap = getLocalXmlTranslations();
}

QString PamTranslator::trans(const QString &errorTxt, bool force,
                             const QString &emptyMapFallback)
{
    if (m_ADomainErrorDetailMap.isEmpty())
        return emptyMapFallback;

    QString content;
    if (findTranslation(errorTxt, &content))
        return content;

    // 如果force为true,没有对应方案时用complexity constraints的翻译作为结果
    if (force) {
        QString complexity;
        if (findTranslation(QStringLiteral("complexity constraints"), &complexity)) {
            qInfo() << Q_FUNC_INFO << " No known PAM message, using complexity fallback";
            return complexity;
        }
    }

    return emptyMapFallback;
}

QString PamTranslator::transMessages(const QStringList &texts, bool force,
                                     const QString &emptyMapFallback)
{
    if (m_ADomainErrorDetailMap.isEmpty())
        return emptyMapFallback;

    for (auto it = texts.crbegin(); it != texts.crend(); ++it) {
        const QString text = it->trimmed();
        if (text.isEmpty())
            continue;
        QString translation;
        if (findTranslation(text, &translation))
            return translation;
    }

    if (force) {
        QString complexity;
        if (findTranslation(QStringLiteral("complexity constraints"), &complexity)) {
            qInfo() << Q_FUNC_INFO << " No known PAM message, using complexity fallback";
            return complexity;
        }
    }

    return emptyMapFallback;
}

void PamTranslator::setLocal(const QString &localName)
{
    if (m_local == localName) {
        return;
    }

    qCDebug(DDE_SHELL) << "switch to local : " << m_local;

    m_local = localName;
    m_ADomainErrorDetailMap.clear();
    m_ADomainErrorDetailMap = getLocalXmlTranslations();
}

QMap<QString, QString> PamTranslator::getLocalXmlTranslations()
{
    QMap<QString, QString> translationsMap;

    auto tsPath = DConfigHelper::instance()->getConfig("pamTranslationTSPrefix", "").toString();
    if (tsPath.isEmpty()) {
        return translationsMap;
    }

    QFile file(tsPath + m_local + ".ts");
    qDebug() << "getLocalXmlTranslations xmlFilePath : " << file.fileName();
    if (!file.exists()) {
        qCWarning(DDE_SHELL) << "File not exist : " << file.fileName();
        return translationsMap;
    }

    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        qCWarning(DDE_SHELL) << "Open file failed : " << file.fileName();
        return translationsMap;
    }

    QXmlStreamReader xml(&file);
    while (!xml.atEnd() && !xml.hasError()) {
        xml.readNext();

        if (xml.isStartElement() && xml.name() == "message") {
            QString source;
            QString translation;

            while (xml.readNextStartElement()) {
                if (xml.name() == "source") {
                    source = xml.readElementText();
                } else if (xml.name() == "translation") {
                    translation = xml.readElementText();
                }
            }

            if (!source.isEmpty() && !translation.isEmpty()) {
                translationsMap[source] = translation;
            }
        }
    }
    file.close();

    return translationsMap;
}

bool PamTranslator::findTranslation(const QString &content, QString *translation) const
{
    if (!translation)
        return false;

    if (m_ADomainErrorDetailMap.contains(content)) {
        *translation = m_ADomainErrorDetailMap.value(content);
        return true;
    }

    const QString data = content.toLower();
    const QStringList lines = data.split("\n", Qt::SkipEmptyParts);
    const QString serverTitleLower = serverTitle.toLower();
    const QString serverTitleLower2 = serverTitle2.toLower();
    QString result;

    for (auto line : lines) {
        auto currentLine = line;
        currentLine = currentLine.replace(serverTitleLower, "");
        currentLine = currentLine.replace(serverTitleLower2, "");
        currentLine = currentLine.trimmed();

        for (auto it = m_ADomainErrorDetailMap.cbegin(); it != m_ADomainErrorDetailMap.cend(); ++it) {
            if (it.key().toLower() == currentLine) {
                *translation = it.value();
                return true;
            }
        }

        // 取最长内容翻译
        int matchDelta = INT_MAX;
        for (auto it = m_ADomainErrorDetailMap.cbegin(); it != m_ADomainErrorDetailMap.cend(); ++it) {
            const QString key = it.key().toLower();
            if (currentLine.contains(key)) {
                const QString candidate = it.value();
                if (!candidate.isEmpty()) {
                    const auto delta = qAbs(currentLine.size() - key.size());
                    if (delta < matchDelta) {
                        result = candidate;
                        matchDelta = delta;
                    }
                }
            }
        }
    }

    // 尝试取最后一个匹配项，避免翻译冲突
    if (!result.isEmpty()) {
        *translation = result;
        return true;
    }

    return false;
}
