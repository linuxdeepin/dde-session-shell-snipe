// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef PAMTRANSLATOR_H
#define PAMTRANSLATOR_H

#include <QObject>
#include <QMap>
#include <QStringList>

class PamTranslator : public QObject
{
    Q_OBJECT
public:
    static PamTranslator *instance();
    // Returns the matching translation, or emptyMapFallback when the map is
    // empty or no key matches. Forced domain lookups use the complexity
    // fallback when available; raw PAM text is never returned.
    QString trans(const QString &text, bool force = false,
                  const QString &emptyMapFallback = {});
    // Tries the newest PAM message first (texts are ordered oldest-to-newest)
    // and returns the first known translation. Unmatched text falls back to
    // emptyMapFallback without ever being shown raw.
    QString transMessages(const QStringList &texts, bool force = false,
                          const QString &emptyMapFallback = {});
    void setLocal(const QString &);

private:
    explicit PamTranslator(QObject *parent = nullptr);
    PamTranslator(const PamTranslator &) = delete;
    PamTranslator &operator=(const PamTranslator &) = delete;

    QMap<QString, QString> getLocalXmlTranslations();
    bool findTranslation(const QString &content, QString *translation) const;

private:
    QMap<QString, QString> m_ADomainErrorDetailMap;
    QString m_local;
};

#endif // PAMTRANSLATOR_H
