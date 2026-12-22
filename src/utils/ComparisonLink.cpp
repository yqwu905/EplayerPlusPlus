#include "ComparisonLink.h"
#include "FileUtils.h"

#include <QDir>
#include <QFileInfo>
#include <QUrlQuery>
#include <algorithm>

namespace
{
// Prefer an exact ID. A name shared by two saved accounts must never pick
// one based on the order in which the accounts were configured.
QString resolveServer(const QString &key, const QList<SshServerConfig> &servers)
{
    QString id;
    bool ambiguous = false;
    for (const auto &server : servers) {
        if (server.id == key) {
            return server.id;
        }
        if (server.name.compare(key, Qt::CaseInsensitive) == 0 ||
            server.configHost.compare(key, Qt::CaseInsensitive) == 0 ||
            server.host.compare(key, Qt::CaseInsensitive) == 0 ||
            server.targetSummary().compare(key, Qt::CaseInsensitive) == 0) {
            ambiguous |= !id.isEmpty();
            id = server.id;
        }
    }
    return ambiguous ? QString() : id;
}

QString shareableFolder(const QString &folder, const QList<SshServerConfig> &servers)
{
    const auto path = SshPath::parse(folder);
    if (path.valid) {
        for (const auto &server : servers) {
            if (server.id == path.serverId) {
                const QString name = server.effectiveDisplayName();
                if (!name.isEmpty() && !name.contains('/') && resolveServer(name, servers) == server.id) {
                    return SshPath::make(name, path.remotePath);
                }
                break;
            }
        }
    }
    return folder;
}
} // namespace

namespace ComparisonLink
{

QList<Column> parse(const QUrl &url, const QList<SshServerConfig> &servers, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) {
            *error = message;
        }
        return QList<Column>{};
    };
    if (error) {
        error->clear();
    }
    if (!url.isValid() || url.scheme() != QStringLiteral("imagecompare") ||
        url.authority() != QStringLiteral("compare") || url.hasFragment() ||
        (!url.path().isEmpty() && url.path() != QStringLiteral("/"))) {
        return fail(QObject::tr("请使用 imagecompare://compare 格式的对比链接。"));
    }

    QStringList folders;
    QStringList images;
    const auto items = QUrlQuery(url).queryItems(QUrl::FullyDecoded);
    for (const auto &[key, value] : items) {
        if (std::any_of(value.cbegin(), value.cend(), [](QChar ch) {
                return ch.category() == QChar::Other_Control;
            })) {
            return fail(QObject::tr("目录或文件名包含无效字符。"));
        }
        if (key == QStringLiteral("dir")) {
            folders.append(value);
        } else if (key == QStringLiteral("image")) {
            if (!value.isEmpty() && (value.contains('/') || value.contains('\\') ||
                                     !FileUtils::hasSupportedImageExtension(value))) {
                return fail(QObject::tr("image 请填写目录内的图片文件名。"));
            }
            images.append(value);
        } else {
            return fail(QObject::tr("对比链接仅支持 dir 和 image 参数。"));
        }
    }
    if (folders.isEmpty() || (images.size() > 1 && images.size() != folders.size())) {
        return fail(QObject::tr("请指定至少一个 dir，可共用一个 image 或为每个目录分别指定 image。"));
    }

    QList<Column> columns;
    for (const QString &folder : folders) {
        QString path;
        if (SshPath::isSshPath(folder)) {
            const auto ssh = SshPath::parse(folder);
            const QString id = ssh.valid ? resolveServer(ssh.serverId, servers) : QString();
            if (id.isEmpty()) {
                return fail(QObject::tr("第 %1 个目录无法匹配唯一的 SSH 服务器，请在 SSH 中添加服务器或使用其唯一名称。")
                            .arg(columns.size() + 1));
            }
            path = SshPath::make(id, ssh.remotePath);
        } else {
            path = QDir::fromNativeSeparators(folder);
            if (!QDir::isAbsolutePath(path) || path.startsWith(':') || path.startsWith("//")) {
                return fail(QObject::tr("dir 请使用本地绝对路径或 ssh://服务器/目录。"));
            }
            path = QDir::cleanPath(path);
            if (!QFileInfo(path).isDir()) {
                return fail(QObject::tr("找不到本地目录 %1").arg(path));
            }
        }
        columns.append({path, images.size() == 1 ? images.first() : images.value(columns.size())});
    }
    return columns;
}

QString create(const QList<Column> &columns, const QList<SshServerConfig> &servers)
{
    if (columns.isEmpty()) {
        return {};
    }
    auto encode = [](const QString &value) {
        return QString::fromLatin1(QUrl::toPercentEncoding(value, "/:@"));
    };
    const QString &first = columns.first().fileName;
    const bool shared = std::all_of(columns.cbegin(), columns.cend(), [&](const Column &column) {
        return column.fileName == first;
    });
    QStringList query;
    for (const auto &column : columns) {
        query << QStringLiteral("dir=") + encode(shareableFolder(column.folderPath, servers));
        if (!shared) {
            query << QStringLiteral("image=") + encode(column.fileName);
        }
    }
    if (shared && !first.isEmpty()) {
        query << QStringLiteral("image=") + encode(first);
    }
    return QStringLiteral("imagecompare://compare?") + query.join('&');
}

} // namespace ComparisonLink
