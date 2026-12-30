/*
 *    This software is in the public domain, furnished "as is", without technical
 *    support, and with no warranty, express or implied, as to its usefulness for
 *    any purpose.
 *
 */

#include <QtTest>

#include <QAction>
#include <QLabel>

#include "mainwindow/mainwindow.h"
#include "mainwindow/modalwrapperwidget.h"

using namespace OCC;

class TestMainWindow : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    // Closing a modal widget after the checked view action was removed, as happens when its account
    // is removed, leaves no checked action to switch back to.
    void testEndModalWidgetWithoutCheckedAction()
    {
        MainWindow window;

        auto *view = new QLabel(QStringLiteral("account"));
        auto *action = new QAction(QStringLiteral("account"), &window);
        action->setCheckable(true);
        action->setData(QVariant::fromValue<QWidget *>(view));
        window.addAccountAction(action);
        action->setChecked(true);

        auto *modal = new ModalWrapperWidget(new QLabel(QStringLiteral("modal")), nullptr);
        QPointer<ModalWrapperWidget> modalGuard = modal;
        window.showModalWidget(modal);

        window.removeAction(action);
        Q_EMIT modal->finished();

        QTRY_VERIFY(modalGuard.isNull());
    }
};

QTEST_MAIN(TestMainWindow)
#include "testmainwindow.moc"
