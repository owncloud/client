/*
 *    This software is in the public domain, furnished "as is", without technical
 *    support, and with no warranty, express or implied, as to its usefulness for
 *    any purpose.
 *
 */

#include "gui/accountstate.h"

#include "testutils/syncenginetestutils.h"
#include "testutils/testutils.h"

#include <QJsonDocument>
#include <QTest>

using namespace std::chrono_literals;
using namespace OCC;

namespace {

// gives the test access to the slot the ConnectionValidator reports to
class TestableAccountState : public AccountState
{
public:
    using AccountState::AccountState;

    void reportConnected() { slotConnectionValidatorResult(ConnectionValidator::Connected, {}); }
};

QByteArray ocsReply(const QVariantMap &data)
{
    return QJsonDocument::fromVariant(
        QVariantMap{{QStringLiteral("ocs"), QVariantMap{{QStringLiteral("meta"), QVariantMap{{QStringLiteral("statuscode"), 200}}}, {QStringLiteral("data"), data}}}})
        .toJson();
}

}

class TestAccountState : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    // The ConnectionValidator reports Connected on every successful check. A second report while
    // the server settings are still being fetched must not start a second fetch: the two runners
    // finishing out of order left the AccountState calling deleteLater() on a null pointer.
    void testConnectedTwiceWhileFetchingServerSettings()
    {
        std::ignore = TestUtils::folderMan();

        auto *account = new Account(QUuid::createUuid(), QStringLiteral("admin"), QUrl(QStringLiteral("http://localhost/owncloud")));
        auto *am = new FakeAM({}, nullptr);
        account->setCredentials(new FakeCredentials(account, am, account));
        account->setCapabilities({account->url(), TestUtils::testCapabilities()});

        int capabilitiesRequests = 0;
        int userRequests = 0;
        am->setOverride([&](QNetworkAccessManager::Operation op, const QNetworkRequest &request, QIODevice *) -> QNetworkReply * {
            const QString path = request.url().path();
            if (path.endsWith(QLatin1String("ocs/v2.php/cloud/capabilities"))) {
                // the first fetch answers late, so that a second one would finish first
                const auto delay = capabilitiesRequests++ == 0 ? 200ms : 0ms;
                return new DelayedReply<FakePayloadReply>(
                    delay, op, request, ocsReply({{QStringLiteral("capabilities"), TestUtils::testCapabilities()}}), am);
            }
            if (path.endsWith(QLatin1String("ocs/v2.php/cloud/user"))) {
                ++userRequests;
                return new FakePayloadReply(
                    op, request, ocsReply({{QStringLiteral("id"), QStringLiteral("admin")}, {QStringLiteral("display-name"), QStringLiteral("Admin")}}), am);
            }
            return new FakeHangingReply(op, request, am);
        });

        auto *accountState = new TestableAccountState(account);

        accountState->reportConnected();
        QCOMPARE(accountState->state(), AccountState::Connected);
        accountState->reportConnected();

        QTRY_COMPARE(userRequests, 1);
        // let the deferred deletes and any late reply run
        QTest::qWait(500);

        QCOMPARE(capabilitiesRequests, 1);
        QCOMPARE(userRequests, 1);
        QCOMPARE(accountState->state(), AccountState::Connected);

        delete accountState;
        delete account;
    }
};

QTEST_GUILESS_MAIN(TestAccountState)
#include "testaccountstate.moc"
