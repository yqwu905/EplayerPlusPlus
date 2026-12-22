#ifndef COMPARISONLINK_H
#define COMPARISONLINK_H

#include "SshTypes.h"

#include <QList>
#include <QUrl>

namespace ComparisonLink
{

struct Column {
    QString folderPath; // Absolute local path or canonical ssh://<serverId>/... path
    QString fileName;   // Empty leaves this column unselected
};

// Resolve all columns before changing the current session. Empty indicates an error.
QList<Column> parse(const QUrl &url, const QList<SshServerConfig> &servers, QString *error);
QString create(const QList<Column> &columns, const QList<SshServerConfig> &servers);

} // namespace ComparisonLink

#endif // COMPARISONLINK_H
