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

    void report(ConnectionValidator::Status status) { slotConnectionValidatorResult(status, {}); }
};

QByteArray ocsReply(const QVariantMap &data)
{
    return QJsonDocument::fromVariant(
        QVariantMap{{QStringLiteral("ocs"), QVariantMap{{QStringLiteral("meta"), QVariantMap{{QStringLiteral("statuscode"), 200}}}, {QStringLiteral("data"), data}}}})
        .toJson();
}

// An account whose server answers the requests of FetchServerSettingsRunner. The first capabilities request is
// answered late, with firstCapabilitiesStatus, so that anything started after it finishes first.
struct FakeServer
{
    explicit FakeServer(int firstCapabilitiesStatus)
    {
        std::ignore = TestUtils::folderMan();

        account = new Account(QUuid::createUuid(), QStringLiteral("admin"), QUrl(QStringLiteral("http://localhost/owncloud")));
        auto *am = new FakeAM({}, nullptr);
        account->setCredentials(new FakeCredentials(account, am, account));
        account->setCapabilities({account->url(), TestUtils::testCapabilities()});

        am->setOverride([this, am, firstCapabilitiesStatus](QNetworkAccessManager::Operation op, const QNetworkRequest &request, QIODevice *) -> QNetworkReply * {
            const QString path = request.url().path();
            if (path.endsWith(QLatin1String("ocs/v2.php/cloud/capabilities"))) {
                if (capabilitiesRequests++ == 0) {
                    if (firstCapabilitiesStatus != 200) {
                        return new DelayedReply<FakeErrorReply>(200ms, op, request, am, firstCapabilitiesStatus);
                    }
                    return new DelayedReply<FakePayloadReply>(
                        200ms, op, request, ocsReply({{QStringLiteral("capabilities"), TestUtils::testCapabilities()}}), am);
                }
                return new FakePayloadReply(op, request, ocsReply({{QStringLiteral("capabilities"), TestUtils::testCapabilities()}}), am);
            }
            if (path.endsWith(QLatin1String("ocs/v2.php/cloud/user"))) {
                ++userRequests;
                return new FakePayloadReply(
                    op, request, ocsReply({{QStringLiteral("id"), QStringLiteral("admin")}, {QStringLiteral("display-name"), QStringLiteral("Admin")}}), am);
            }
            return new FakeHangingReply(op, request, am);
        });

        accountState = new TestableAccountState(account);
    }

    ~FakeServer()
    {
        delete accountState;
        delete account;
    }

    Account *account;
    TestableAccountState *accountState;
    int capabilitiesRequests = 0;
    int userRequests = 0;
};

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
        FakeServer server(200);

        server.accountState->report(ConnectionValidator::Connected);
        QCOMPARE(server.accountState->state(), AccountState::Connected);
        server.accountState->report(ConnectionValidator::Connected);

        QTRY_COMPARE(server.userRequests, 1);
        // let the deferred deletes and any late reply run
        QTest::qWait(500);

        QCOMPARE(server.capabilitiesRequests, 1);
        QCOMPARE(server.userRequests, 1);
        QCOMPARE(server.accountState->state(), AccountState::Connected);
    }

    void testReconnectWhileFetchingServerSettings_data()
    {
        QTest::addColumn<int>("firstCapabilitiesStatus");
        QTest::newRow("first fetch fails") << 500;
        QTest::newRow("first fetch succeeds") << 200;
    }

    // A fetch that was running when the connection got lost must not hold up the fetch for the next
    // connection. It is stopped: a late failure must not put that connection into an error state, and
    // a late success must not go on to fetch the user info a second time.
    void testReconnectWhileFetchingServerSettings()
    {
        QFETCH(int, firstCapabilitiesStatus);
        FakeServer server(firstCapabilitiesStatus);

        server.accountState->report(ConnectionValidator::Connected);
        QCOMPARE(server.accountState->state(), AccountState::Connected);
        server.accountState->report(ConnectionValidator::Timeout);
        QCOMPARE(server.accountState->state(), AccountState::NetworkError);
        server.accountState->report(ConnectionValidator::Connected);
        QCOMPARE(server.accountState->state(), AccountState::Connected);

        QTRY_COMPARE(server.userRequests, 1);
        // give the first fetch time to answer, had it not been stopped
        QTest::qWait(500);

        QCOMPARE(server.capabilitiesRequests, 2);
        QCOMPARE(server.userRequests, 1);
        QCOMPARE(server.accountState->state(), AccountState::Connected);
    }
};

QTEST_GUILESS_MAIN(TestAccountState)
#include "testaccountstate.moc"
