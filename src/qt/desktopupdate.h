// Distributed under the MIT software license, see COPYING.
#ifndef AGRARIAN_QT_DESKTOPUPDATE_H
#define AGRARIAN_QT_DESKTOPUPDATE_H

#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>
#include <QVersionNumber>

namespace desktopupdate {
constexpr int maxResponse = 64 * 1024;

inline QUrl releaseUrl(const QByteArray& body, const QVersionNumber& installed)
{
    if (body.size() > maxResponse) return {};
    const auto release = QJsonDocument::fromJson(body).object();
    if (release.value(QStringLiteral("draft")).toBool(true) ||
        release.value(QStringLiteral("prerelease")).toBool(true)) return {};
    const auto tag = release.value(QStringLiteral("tag_name")).toString();
    static const QRegularExpression version(
        QStringLiteral("\\Av(?:0|[1-9][0-9]{0,3})\\.(?:0|[1-9][0-9]{0,3})\\.(?:0|[1-9][0-9]{0,3})\\z"));
    if (!version.match(tag).hasMatch() || QVersionNumber::fromString(tag.mid(1)) <= installed) return {};
    // Never use a URL supplied by the response.
    return QUrl(QStringLiteral("https://github.com/pacificao/agrarian-core/releases/tag/") + tag);
}
}

#endif
