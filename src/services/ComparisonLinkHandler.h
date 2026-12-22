#ifndef COMPARISONLINKHANDLER_H
#define COMPARISONLINKHANDLER_H

#include <QLocalServer>
#include <QUrl>

class ComparisonLinkHandler final : public QObject
{
    Q_OBJECT

public:
    ComparisonLinkHandler();

    // Only URL launches are forwarded. Normal launches can still open new windows.
    bool forwardOrListen(const QStringList &arguments);

#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
    static bool registerForCurrentUser();
#endif

signals:
    void openRequested(const QUrl &url);

protected:
    bool eventFilter(QObject *object, QEvent *event) override;

private:
    QLocalServer m_server;
};

#endif // COMPARISONLINKHANDLER_H
