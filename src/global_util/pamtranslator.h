// SPDX-FileCopyrightText: 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef PAMTRANSLATOR_H
#define PAMTRANSLATOR_H

#include <QObject>
#include <QMap>

class PamTranslator : public QObject
{
    Q_OBJECT
public:
    static PamTranslator *instance();
    // emptyMapFallback is returned when the translation map is empty; for
    // non-forced lookups it is also used when no key matches, so callers never
    // receive raw PAM text. Forced domain lookups keep the complexity fallback.
    QString trans(const QString &text, bool force = false,
                  const QString &emptyMapFallback = {});
    void setLocal(const QString &);

private:
    explicit PamTranslator(QObject *parent = nullptr);
    PamTranslator(const PamTranslator &) = delete;
    PamTranslator &operator=(const PamTranslator &) = delete;

    QMap<QString, QString> getLocalXmlTranslations();
    QString getTranslation(const QString &content);

private:
    QMap<QString, QString> m_ADomainErrorDetailMap;
    QString m_local;
};

#endif // PAMTRANSLATOR_H
