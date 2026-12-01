/*
 *    This software is in the public domain, furnished "as is", without technical
 *    support, and with no warranty, express or implied, as to its usefulness for
 *    any purpose.
 *
 */

#include <QtTest>

#include "resources/iconresources.h"
#include "theme.h"

using namespace OCC;

class TestTheme : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void testBrandingIconsResolve_data()
    {
        QTest::addColumn<QString>("name");

        const auto *theme = Theme::instance();
        QTest::newRow("applicationIconName") << theme->applicationIconName();
        QTest::newRow("aboutIconName") << theme->aboutIconName();
        QTest::newRow("wizardHeaderLogoName") << theme->wizardHeaderLogoName();
        if (!theme->wizardFooterLogoName().isEmpty()) {
            QTest::newRow("wizardFooterLogoName") << theme->wizardFooterLogoName();
        }
    }

    // Every branding icon name the theme hands out must name an icon in the "universal" resources.
    // Resource paths are case sensitive: an unresolved name shows the missing-icon placeholder (a trash bin)
    // in the title bars, the tray menu and the about dialog.
    void testBrandingIconsResolve()
    {
        QFETCH(QString, name);
        QVERIFY2(!IconResources::findIconPath(QStringLiteral("universal"), name).isEmpty(), qPrintable(name));
    }
};

QTEST_GUILESS_MAIN(TestTheme)
#include "testtheme.moc"
