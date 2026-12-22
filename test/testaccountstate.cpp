/*
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License
 * for more details.
 */

#include <QtTest>

#include <algorithm>

#include "gui/accountstate.h"
#include "libsync/network/accessmanager.h"
#include "libsync/creds/abstractcredentials.h"

#include "testutils/syncenginetestutils.h"
#include "testutils/testutils.h"

using namespace std::chrono_literals;
using namespace OCC;

namespace {
class FetchedCredentials : public FakeCredentials
{
public:
    FetchedCredentials(Account *account, const FakeAM::Override &server)
        : FakeCredentials(account, account)
        , _server(server)
    {
        _wasEverFetched = true;
    }

    // like the real credentials: every connection check takes ownership of a fresh access manager
    OCC::AccessManager *createAccessManager() const override
    {
        auto *am = new FakeAM(nullptr);
        am->setOverride(_server);
        return am;
    }

private:
    FakeAM::Override _server;
};

enum class UserReply { Success, Slow, Hang, Unauthorized, ServerError };

// Drives a real AccountState through its public interface against a fake server.
struct Fixture
{
    Account account{QUuid::createUuid(), QStringLiteral("admin"), QUrl(QStringLiteral("http://localhost/owncloud"))};
    FetchedCredentials *credentials = nullptr;
    std::unique_ptr<AccountState> state;
    UserReply userReply = UserReply::Success;
    int capabilitiesRequests = 0;
    int userRequests = 0;

    Fixture()
    {
        std::ignore = TestUtils::folderMan();
        const auto capabilities = TestUtils::testCapabilities();
        credentials = new FetchedCredentials(&account, [this, capabilities](auto op, const QNetworkRequest &request, QIODevice *) -> QNetworkReply * {
            const auto path = request.url().path();
            if (path.endsWith(QLatin1String("status.php"))) {
                return new FakePayloadReply(op, request,
                    R"({"installed":true,"maintenance":false,"needsDbUpgrade":false,"version":"10.11.0.0","versionstring":"10.11.0","edition":"","productname":"test","product":"test","productversion":"4.0.5"})",
                    &account);
            }
            if (path.endsWith(QLatin1String("cloud/capabilities"))) {
                ++capabilitiesRequests;
                const QJsonObject data{{QStringLiteral("capabilities"), QJsonObject::fromVariantMap(capabilities)}};
                return new FakePayloadReply(op, request, ocs(data), &account);
            }
            if (path.endsWith(QLatin1String("cloud/user"))) {
                ++userRequests;
                switch (userReply) {
                case UserReply::Success:
                    return new FakePayloadReply(op, request, ocs({{QStringLiteral("id"), QStringLiteral("admin")}}), &account);
                case UserReply::Slow:
                    return new DelayedReply<FakePayloadReply>(300ms, op, request, ocs({{QStringLiteral("id"), QStringLiteral("admin")}}), &account);
                case UserReply::Hang:
                    return new FakeHangingReply(op, request, &account);
                case UserReply::Unauthorized:
                    return new FakeErrorReply(op, request, &account, 401);
                case UserReply::ServerError:
                    return new FakeErrorReply(op, request, &account, 500);
                }
            }
            return nullptr;
        });
        account.setCredentials(credentials);
        account.setCapabilities({account.url(), capabilities});
        state = std::make_unique<AccountState>(&account);
    }

    static QByteArray ocs(const QJsonObject &data)
    {
        return QJsonDocument(
            QJsonObject{{QStringLiteral("ocs"), QJsonObject{{QStringLiteral("meta"), QJsonObject{{QStringLiteral("statuscode"), 200}}}, {QStringLiteral("data"), data}}}})
            .toJson();
    }

    int activeFetches() const
    {
        const auto children = state->children();
        return std::count_if(children.cbegin(), children.cend(), [](const QObject *o) { return o->inherits("OCC::FetchServerSettingsRunner"); });
    }

    // the single shot timers owned by the account state
    QList<QTimer *> pollTimers() const
    {
        auto timers = state->findChildren<QTimer *>(Qt::FindDirectChildrenOnly);
        timers.removeIf([](const QTimer *t) { return !t->isSingleShot(); });
        return timers;
    }

    bool settled(int fetches) const { return state->isConnected() && capabilitiesRequests == fetches && activeFetches() == 0; }
};
}

class TestAccountState : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void testReauthenticationDuringFetch()
    {
        Fixture f;
        f.userReply = UserReply::Hang;
        f.state->checkConnectivity();
        QTRY_COMPARE(f.userRequests, 1);

        f.userReply = UserReply::Success;
        Q_EMIT f.credentials->fetched();
        QTRY_VERIFY(f.settled(2));
        QVERIFY(!f.account.jobQueue()->isBlocked());
    }

    void testDisconnectDuringFetch()
    {
        Fixture f;
        f.userReply = UserReply::Hang;
        f.state->checkConnectivity();
        QTRY_COMPARE(f.userRequests, 1);

        f.userReply = UserReply::Success;
        f.state->freshConnectionAttempt();
        QTRY_VERIFY(f.settled(2));
    }

    void testRunningFetchIsNotRestarted()
    {
        Fixture f;
        f.userReply = UserReply::Slow;
        f.state->checkConnectivity();
        QTRY_COMPARE(f.userRequests, 1);

        // a blocking connection check, as after an unsupported redirect, succeeds while the fetch is running
        Q_EMIT f.account.unknownConnectionState();
        QVERIFY(f.account.jobQueue()->isBlocked());
        QTRY_VERIFY(f.settled(1));
        QCOMPARE(f.userRequests, 1);
        QVERIFY(!f.account.jobQueue()->isBlocked());
    }

    void testRejectedCredentialsKeepQueueBlocked()
    {
        Fixture f;
        f.state->checkConnectivity();
        QTRY_VERIFY(f.settled(1));

        f.userReply = UserReply::Unauthorized;
        Q_EMIT f.credentials->fetched();
        Q_EMIT f.account.unknownConnectionState();
        QTRY_COMPARE(f.userRequests, 2);
        QTRY_COMPARE(f.activeFetches(), 0);
        QVERIFY(f.account.jobQueue()->isBlocked());

        f.userReply = UserReply::Success;
        Q_EMIT f.credentials->fetched();
        QTRY_VERIFY(f.settled(3));
        QVERIFY(!f.account.jobQueue()->isBlocked());
    }

    void testSinglePollTimer()
    {
        Fixture f;
        f.state->checkConnectivity();
        QTRY_VERIFY(f.settled(1));
        for (int i = 2; i <= 4; ++i) {
            Q_EMIT f.credentials->fetched();
            QTRY_VERIFY(f.settled(i));
        }
        const auto timers = f.pollTimers();
        QCOMPARE(timers.size(), 1);
        QVERIFY(timers.first()->isActive());
        QCOMPARE(timers.first()->intervalAsDuration(), 1h);

        // a failed poll must not end polling
        f.userReply = UserReply::ServerError;
        timers.first()->start(0);
        QTRY_VERIFY(!f.state->isConnected());
        QCOMPARE(f.capabilitiesRequests, 5);
        QVERIFY(timers.first()->isActive());
        QCOMPARE(timers.first()->intervalAsDuration(), 1h);
    }
};

QTEST_GUILESS_MAIN(TestAccountState)
#include "testaccountstate.moc"
