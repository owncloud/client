/*
 *    This software is in the public domain, furnished "as is", without technical
 *    support, and with no warranty, express or implied, as to its usefulness for
 *    any purpose.
 *
 */

#include <QtTest/QtTest>
#include <QDesktopServices>

#include "common/asserts.h"
#include "creds/credentials.h"
#include "creds/oauth.h"
#include "testutils/syncenginetestutils.h"
#include "theme.h"

#include <config/appconfig.h>

using namespace std::chrono_literals;
using namespace OCC;

class DesktopServiceHook : public QObject
{
    Q_OBJECT
Q_SIGNALS:
    void hooked(const QUrl &);

public:
    DesktopServiceHook() { QDesktopServices::setUrlHandler(QStringLiteral("oauthtest"), this, "hooked"); }
    ~DesktopServiceHook() { QDesktopServices::unsetUrlHandler(QStringLiteral("oauthtest")); }
};

static const QUrl sOpenIdBaseURL(QStringLiteral("oauthtest://auth.example.com"));
static const QUrl sOpenIdAuthURL(QStringLiteral("oauthtest://auth.example.com/realms/test/protocol/openid-connect/auth"));


class FakePostReply : public QNetworkReply
{
    Q_OBJECT
public:
    std::unique_ptr<QIODevice> payload;
    bool aborted = false;

    FakePostReply(QNetworkAccessManager::Operation op, const QNetworkRequest &request,
                  std::unique_ptr<QIODevice> payload_, QObject *parent)
        : QNetworkReply{parent}, payload{std::move(payload_)}
    {
        setRequest(request);
        setUrl(request.url());
        setOperation(op);
        open(QIODevice::ReadOnly);
        payload->open(QIODevice::ReadOnly);
        QMetaObject::invokeMethod(this, &FakePostReply::respond, Qt::QueuedConnection);
    }

    Q_INVOKABLE virtual void respond() {
        if (aborted) {
            setError(OperationCanceledError, QStringLiteral("Operation Canceled"));
            Q_EMIT metaDataChanged();
            checkedFinished();
            return;
        }
        setHeader(QNetworkRequest::ContentLengthHeader, payload->size());
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 200);
        Q_EMIT metaDataChanged();
        if (bytesAvailable())
            Q_EMIT readyRead();
        checkedFinished();
    }

    void abort() override {
        aborted = true;
    }

    void checkedFinished() {
        if (!isFinished()) {
            setFinished(true);
            Q_EMIT finished();
        }
    }

    qint64 bytesAvailable() const override {
        if (aborted)
            return 0;
        return payload->bytesAvailable();
    }

    qint64 readData(char *data, qint64 maxlen) override {
        return payload->read(data, maxlen);
    }
};

// Reply with a small delay
class SlowFakePostReply : public FakePostReply {
    Q_OBJECT
public:
    using FakePostReply::FakePostReply;
    void respond() override {
        // override of FakePostReply::respond, will call the real one with a delay.
        QTimer::singleShot(100ms, this, [this] { this->FakePostReply::respond(); });
    }
};


class OAuthTestCase : public QObject
{
    Q_OBJECT
    DesktopServiceHook desktopServiceHook;

protected:
    QString _expectedClientId = Theme::instance()->oauthClientId();

public:
    enum State { StartState,
        StatusPhpState,
        BrowserOpened,
        TokenAsked,
        UserInfoFetched,
        CustomState } state = StartState;
    Q_ENUM(State);

    QString localHost = QStringLiteral("127.0.0.1");
    bool replyToBrowserOk = false;
    bool gotAuthOk = false;
    virtual bool done() const { return replyToBrowserOk && gotAuthOk; }

    FakeAM *fakeAm = nullptr;
    QNetworkAccessManager realQNAM;
    QPointer<QNetworkReply> browserReply = nullptr;
    QString code = QString::fromUtf8(generateEtag());
    OCC::Account *account;

    std::unique_ptr<AccountBasedOAuth> oauth;

    virtual std::unique_ptr<AccountBasedOAuth> prepareOauth()
    {
        fakeAm = new FakeAM(nullptr);
        account = new Account(QUuid::createUuid(), "admin", sOpenIdBaseURL);

        // the account seizes ownership over the qnam in account->setCredentials(...) by keeping a shared pointer on it
        // therefore, we should never call fakeAm->setThis(...)
        // Lisa todo: ???
        account->setCredentials(new FakeCredentials(account, fakeAm, account));
        fakeAm->setOverride([this](QNetworkAccessManager::Operation op, const QNetworkRequest &req, QIODevice *device) {
            if (req.url().path().endsWith(QLatin1String(".well-known/openid-configuration"))) {
                return this->wellKnownReply(op, req);
            }
            if (req.url().path().endsWith(QLatin1String("status.php"))) {
                return this->statusPhpReply(op, req);
            }
            if (req.url().path().endsWith(QLatin1String("ocs/v2.php/cloud/user")) && req.url().query() == QLatin1String("format=json")) {
                return this->userInfoReply(op, req);
            }
            OC_ASSERT(device);
            OC_ASSERT(device && device->bytesAvailable() > 0); // OAuth2 always sends around POST data.
            return this->tokenReply(op, req, device);
        });

        QObject::connect(&desktopServiceHook, &DesktopServiceHook::hooked, this, &OAuthTestCase::openBrowserHook);

        AppConfig config;
        auto out = std::make_unique<AccountBasedOAuth>(account, config.openIdConfig(), nullptr);
        QObject::connect(out.get(), &OAuth::result, this, &OAuthTestCase::oauthResult);
        return out;
    }

    virtual void test()
    {
        runTest();

        QTRY_VERIFY(done());
    }

    virtual void runTest()
    {
        oauth = prepareOauth();
        oauth->startAuthentication();

        QSignalSpy spy(oauth.get(), &OCC::OAuth::authorisationLinkChanged);
        if (spy.wait()) {
            oauth->openBrowser();
        }
    }

    virtual void openBrowserHook(const QUrl &url) {
        QCOMPARE(state, StatusPhpState);
        state = BrowserOpened;
        QCOMPARE(url.path(), sOpenIdAuthURL.path());
        QVERIFY(url.toString().startsWith(sOpenIdBaseURL.toString()));
        QUrlQuery query(url);
        QCOMPARE(query.queryItemValue(QStringLiteral("response_type")), QLatin1String("code"));
        QCOMPARE(query.queryItemValue(QStringLiteral("client_id")), _expectedClientId);
        QUrl redirectUri(query.queryItemValue(QStringLiteral("redirect_uri")));
        QCOMPARE(redirectUri.host(), localHost);
        redirectUri.setQuery(QStringLiteral("code=%1&state=%2").arg(code, query.queryItemValue(QStringLiteral("state"))));
        createBrowserReply(QNetworkRequest(redirectUri));
    }

    virtual QNetworkReply *createBrowserReply(const QNetworkRequest &request) {
        auto r = request;
        // don't follow the redirect to owncloud://success
        r.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        browserReply = realQNAM.get(r);
        QObject::connect(browserReply, &QNetworkReply::finished, this, &OAuthTestCase::browserReplyFinished);
        return browserReply;
    }

    virtual void browserReplyFinished() {
        QCOMPARE(sender(), browserReply.data());
        QCOMPARE(state, UserInfoFetched);
        browserReply->deleteLater();
        QCOMPARE(QNetworkReply::NoError, browserReply->error());
        QCOMPARE(browserReply->rawHeader("Location"), QByteArray("owncloud://success"));
        replyToBrowserOk = true;
    }

    virtual QNetworkReply *tokenReply(QNetworkAccessManager::Operation op, const QNetworkRequest &req, [[maybe_unused]] QIODevice *device)
    {
        OC_ASSERT(state == BrowserOpened);
        state = TokenAsked;
        OC_ASSERT(op == QNetworkAccessManager::PostOperation);

        auto payload = std::make_unique<QBuffer>();
        payload->setData(tokenReplyPayload());
        return new FakePostReply(op, req, std::move(payload), fakeAm);
    }

    virtual QNetworkReply *statusPhpReply(QNetworkAccessManager::Operation op, const QNetworkRequest &req)
    {
        OC_ASSERT(state == StartState);
        state = StatusPhpState;
        OC_ASSERT(op == QNetworkAccessManager::GetOperation);
        OC_ASSERT(req.url().toString().startsWith(sOpenIdBaseURL.toString()));
        OC_ASSERT(req.url().path() == sOpenIdBaseURL.path() + QStringLiteral("/status.php"));
        auto payload = std::make_unique<QBuffer>();
        payload->setData(statusPhpPayload());
        return new FakePostReply(op, req, std::move(payload), fakeAm);
    }

    virtual QNetworkReply *userInfoReply(QNetworkAccessManager::Operation op, const QNetworkRequest &req)
    {
        OC_ASSERT(state == TokenAsked);
        state = UserInfoFetched;
        OC_ASSERT(op == QNetworkAccessManager::GetOperation);
        OC_ASSERT(req.url().toString().startsWith(sOpenIdBaseURL.toString()));
        OC_ASSERT(req.url().path() == sOpenIdBaseURL.path() + QStringLiteral("/ocs/v2.php/cloud/user"));
        OC_ASSERT(req.url().query() == QStringLiteral("format=json"));
        auto payload = std::make_unique<QBuffer>();
        payload->setData(userInfoPayload());
        return new FakePostReply(op, req, std::move(payload), fakeAm);
    }

    virtual QNetworkReply * wellKnownReply(QNetworkAccessManager::Operation op, const QNetworkRequest & req) {
        OC_ASSERT(op == QNetworkAccessManager::GetOperation);
        QJsonDocument jsondata(QJsonObject{
            {QStringLiteral("authorization_endpoint"), sOpenIdAuthURL.toString()},
            {QStringLiteral("token_endpoint"), QStringLiteral("oauthtest://openidserver/token_endpoint")},
            {QStringLiteral("token_endpoint_auth_methods_supported"), QJsonArray{QStringLiteral("client_secret_post")}},
        });
        return new FakePayloadReply(op, req, jsondata.toJson(), fakeAm);
    }

    virtual QByteArray tokenReplyPayload() const {
        // the dummy server provides the user admin
        QJsonDocument jsondata(QJsonObject{{QStringLiteral("access_token"), QStringLiteral("123")}, {QStringLiteral("refresh_token"), QStringLiteral("456")},
            {QStringLiteral("message_url"), QStringLiteral("owncloud://success")}, {QStringLiteral("user_id"), QStringLiteral("admin")},
            {QStringLiteral("token_type"), QStringLiteral("Bearer")}});
        return jsondata.toJson();
    }

    virtual QByteArray statusPhpPayload() const
    {
        QJsonDocument jsondata(
            QJsonObject{{QStringLiteral("installed"), true}, {QStringLiteral("maintenance"), false}, {QStringLiteral("needsDbUpgrade"), false},
                {QStringLiteral("version"), QStringLiteral("10.5.0.10")}, {QStringLiteral("versionstring"), QStringLiteral("10.5.0")},
                {QStringLiteral("edition"), QStringLiteral("Enterprise")}, {QStringLiteral("productname"), QStringLiteral("ownCloud")}});
        return jsondata.toJson();
    }

    virtual QByteArray userInfoPayload() const
    {
        // the dummy server provides the user admin
        // we don't provide "meta" at the moment, since it is not used
        QJsonDocument jsonData(QJsonObject{{QStringLiteral("ocs"),
            QJsonObject{{QStringLiteral("data"),
                QJsonObject{
                    {QStringLiteral("display-name"), QStringLiteral("Admin")},
                    {QStringLiteral("id"), QStringLiteral("admin")},
                    {QStringLiteral("email"), QStringLiteral("admin@admin.admin")},

                }}}}});
        return jsonData.toJson();
    }

    virtual void oauthResult(OAuth::Result result, const QString &token, const QString &refreshToken)
    {
        QCOMPARE(result, OAuth::LoggedIn);
        QCOMPARE(state, UserInfoFetched);
        QCOMPARE(token, QStringLiteral("123"));
        QCOMPARE(refreshToken, QStringLiteral("456"));
        gotAuthOk = true;
    }
};

// Keep the reply pending until the test finishes it, including across a session change.
class RefreshReply : public FakePayloadReply
{
public:
    using FakePayloadReply::FakePayloadReply;
    void respond() override { }
    void complete(const QByteArray &body, NetworkError error = NoError)
    {
        _body = body;
        if (error != NoError) {
            setAttribute(QNetworkRequest::HttpStatusCodeAttribute, error == ProtocolInvalidOperationError ? 400 : 0);
            setError(error, QStringLiteral("Simulated failure"));
        }
        checkedFinished();
    }
};

class RefreshCredentials : public Credentials
{
public:
    explicit RefreshCredentials(Account *account)
        : Credentials(QStringLiteral("access"), QStringLiteral("refresh"), account)
    {
        account->setCredentials(this);
    }

    using Credentials::_refreshRetry;
    using Credentials::_refreshToken;
    using Credentials::askFromUserLogout;
    using Credentials::askFromUserSucceeded;
    using Credentials::networkAvailable;
    void persist() override { ++writes; }
    int writes = 0;
    mutable QList<RefreshReply *> posts;
    bool holdDiscovery = false;
    mutable RefreshReply *discovery = nullptr;

    OCC::AccessManager *createAccessManager() const override
    {
        auto *am = new FakeAM(_account.data());
        am->setOverride([this, am](auto op, const QNetworkRequest &req, QIODevice *) -> QNetworkReply * {
            if (req.url().path() == QStringLiteral("/status.php"))
                return new FakePayloadReply(op, req, R"({"installed":true})", am);
            if (req.url().path() == QStringLiteral("/.well-known/openid-configuration")) {
                const auto metadata =
                    QByteArrayLiteral(R"({"token_endpoint":"https://auth.example.org/token","token_endpoint_auth_methods_supported":["client_secret_basic"]})");
                if (holdDiscovery) {
                    discovery = new RefreshReply(op, req, metadata, am);
                    return discovery;
                }
                return new FakePayloadReply(op, req, metadata, am);
            }
            if (op == QNetworkAccessManager::PostOperation) {
                posts.append(new RefreshReply(op, req, {}, am));
                return posts.last();
            }
            return new FakePayloadReply(op, req, R"({"value":[]})", am);
        });
        return am;
    }
};

class TestOAuth: public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void testLateRefreshReply_data()
    {
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<QNetworkReply::NetworkError>("error");
        QTest::newRow("success") << QByteArray(R"({"access_token":"stale","refresh_token":"stale"})") << QNetworkReply::NoError;
        QTest::newRow("invalid_grant") << QByteArray(R"({"error":"invalid_grant"})") << QNetworkReply::ProtocolInvalidOperationError;
        QTest::newRow("invalid_request") << QByteArray(R"({"error":"invalid_request"})") << QNetworkReply::ProtocolInvalidOperationError;
        QTest::newRow("timeout") << QByteArray() << QNetworkReply::TimeoutError;
    }

    void testLateRefreshReply()
    {
        QFETCH(QByteArray, body);
        QFETCH(QNetworkReply::NetworkError, error);
        Account account(QUuid::createUuid(), QStringLiteral("test"), sOpenIdBaseURL);
        auto *creds = new RefreshCredentials(&account);
        QVERIFY(creds->refreshAccessToken());
        QTRY_COMPARE(creds->posts.size(), 1);
        creds->askFromUserSucceeded(QStringLiteral("new-access"), QStringLiteral("new-refresh"));
        QVERIFY(creds->refreshAccessToken());
        QSignalSpy fetched(creds, &AbstractCredentials::fetched);
        QSignalSpy failed(creds, &AbstractCredentials::authenticationFailed);
        creds->posts.first()->complete(body, error);
        QCOMPARE(creds->_refreshToken, QStringLiteral("new-refresh"));
        QCOMPARE(creds->writes, 1);
        QCOMPARE(fetched.size(), 0);
        QCOMPARE(failed.size(), 0);
        QVERIFY(!creds->_refreshRetry.isActive());
        QTRY_COMPARE(creds->posts.size(), 2);
        creds->posts.last()->complete(R"({"access_token":"current","refresh_token":"rotated"})");
        QCOMPARE(creds->_refreshToken, QStringLiteral("rotated"));
    }

    void testRefreshCoalescesRetries()
    {
        Account account(QUuid::createUuid(), QStringLiteral("test"), sOpenIdBaseURL);
        auto *creds = new RefreshCredentials(&account);
        QSignalSpy starts(creds, &AbstractCredentials::authenticationStarted);
        QVERIFY(creds->refreshAccessToken());
        QVERIFY(creds->refreshAccessToken());
        QTRY_COMPARE(creds->posts.size(), 1);
        creds->posts.first()->complete({}, QNetworkReply::TimeoutError);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(creds->refreshAccessToken());
        QCOMPARE(starts.size(), 1);
    }

    void testInvalidRequestRetries_data()
    {
        QTest::addColumn<bool>("interleaveTimeout");
        QTest::addColumn<bool>("recover");
        QTest::newRow("exhausted") << false << false;
        QTest::newRow("timeout preserves count") << true << false;
        QTest::newRow("last retry succeeds") << false << true;
    }

    void testInvalidRequestRetries()
    {
        QFETCH(bool, interleaveTimeout);
        QFETCH(bool, recover);
        Account account(QUuid::createUuid(), QStringLiteral("test"), sOpenIdBaseURL);
        auto *creds = new RefreshCredentials(&account);
        QSignalSpy fetched(creds, &AbstractCredentials::fetched);
        QSignalSpy failed(creds, &AbstractCredentials::authenticationFailed);
        const QByteArray invalidRequest = R"({"error":"invalid_request"})";
        QVERIFY(creds->refreshAccessToken());
        const int retries = interleaveTimeout ? 4 : 3;
        for (int attempt = 1; attempt <= retries; ++attempt) {
            QTRY_COMPARE(creds->posts.size(), attempt);
            if (interleaveTimeout && attempt == 2)
                creds->posts.last()->complete({}, QNetworkReply::TimeoutError);
            else
                creds->posts.last()->complete(invalidRequest, QNetworkReply::ProtocolInvalidOperationError);
            QCOMPARE(failed.size(), attempt);
            QCOMPARE(fetched.size(), 0);
            QVERIFY(!account.jobQueue()->isBlocked());
            QCOMPARE(creds->_refreshToken, QStringLiteral("refresh"));
            QVERIFY(creds->_refreshRetry.isActive());
            QCOMPARE(creds->_refreshRetry.interval(), 30000);
            creds->_refreshRetry.start(0);
        }

        QTRY_COMPARE(creds->posts.size(), retries + 1);
        if (recover) {
            creds->posts.last()->complete(R"({"access_token":"new","refresh_token":"rotated"})");
            QCOMPARE(creds->writes, 1);
            QVERIFY(creds->refreshAccessToken());
            QTRY_COMPARE(creds->posts.size(), retries + 2);
            creds->posts.last()->complete(invalidRequest, QNetworkReply::ProtocolInvalidOperationError);
            QVERIFY(creds->_refreshRetry.isActive());
            QCOMPARE(creds->_refreshToken, QStringLiteral("rotated"));
            creds->_refreshRetry.start(0);
            QTRY_COMPARE(creds->posts.size(), retries + 3);
            creds->posts.last()->complete(R"({"error":"invalid_grant"})", QNetworkReply::ProtocolInvalidOperationError);
            QCOMPARE(fetched.size(), 2);
        } else {
            creds->posts.last()->complete(invalidRequest, QNetworkReply::ProtocolInvalidOperationError);
            QCOMPARE(failed.size(), retries + 1);
            QCOMPARE(fetched.size(), 1);
            QCOMPARE(creds->writes, 0);
        }
        QVERIFY(!creds->_refreshRetry.isActive());
        QVERIFY(!creds->refreshAccessToken());
    }

    void testOtherRefreshErrors()
    {
        Account account(QUuid::createUuid(), QStringLiteral("test"), sOpenIdBaseURL);
        auto *creds = new RefreshCredentials(&account);
        QVERIFY(creds->refreshAccessToken());
        QTRY_COMPARE(creds->posts.size(), 1);
        creds->posts.first()->complete({}, QNetworkReply::ContentNotFoundError);
        QCOMPARE(creds->_refreshRetry.interval(), creds->networkAvailable() ? 0 : 30000);
        if (creds->_refreshRetry.interval() != 0)
            creds->_refreshRetry.start(0);
        QTRY_COMPARE(creds->posts.size(), 2);
        creds->posts.last()->complete("invalid_request", QNetworkReply::ProtocolInvalidOperationError);
        // A 400 without a parsed OAuth error uses the network policy.
        QVERIFY(creds->_refreshRetry.isActive());
        creds->_refreshRetry.start(0);
        QTRY_COMPARE(creds->posts.size(), 3);
        creds->posts.last()->complete({}, QNetworkReply::RemoteHostClosedError);
        QCOMPARE(creds->_refreshRetry.isActive(), !creds->networkAvailable());
    }

    void testRefreshSessionChange()
    {
        Account account(QUuid::createUuid(), QStringLiteral("test"), sOpenIdBaseURL);
        auto *creds = new RefreshCredentials(&account);
        QVERIFY(creds->refreshAccessToken());
        QTRY_COMPARE(creds->posts.size(), 1);
        creds->posts.last()->complete({}, QNetworkReply::TimeoutError);
        QVERIFY(creds->_refreshRetry.isActive());
        creds->_refreshRetry.start(0);
        creds->askFromUserSucceeded(QStringLiteral("access2"), QStringLiteral("refresh2"));
        QVERIFY(!creds->_refreshRetry.isActive());
        QVERIFY(creds->refreshAccessToken());
        QTRY_COMPARE(creds->posts.size(), 2);
        creds->posts.last()->complete(R"({"error":"invalid_request"})", QNetworkReply::ProtocolInvalidOperationError);
        QVERIFY(creds->_refreshRetry.isActive());
        creds->_refreshRetry.start(0);
        QSignalSpy starts(creds, &AbstractCredentials::authenticationStarted);
        creds->forgetSensitiveData();
        QVERIFY(!creds->_refreshRetry.isActive());
        QVERIFY(!creds->refreshAccessToken());
        QCoreApplication::processEvents();
        QCOMPARE(starts.size(), 0);
        QCOMPARE(creds->posts.size(), 2);
    }

    void testDestroyAccountDuringRetry()
    {
        auto account = std::make_unique<Account>(QUuid::createUuid(), QStringLiteral("test"), sOpenIdBaseURL);
        auto *creds = new RefreshCredentials(account.get());
        QVERIFY(creds->refreshAccessToken());
        QTRY_COMPARE(creds->posts.size(), 1);
        creds->posts.first()->complete({}, QNetworkReply::TimeoutError);
        QPointer<QTimer> timer = &creds->_refreshRetry;
        QVERIFY(timer->isActive());
        account.reset();
        QVERIFY(!timer);
    }

    void testLogoutDuringDiscovery()
    {
        Account account(QUuid::createUuid(), QStringLiteral("test"), sOpenIdBaseURL);
        auto *creds = new RefreshCredentials(&account);
        creds->holdDiscovery = true;
        QVERIFY(creds->refreshAccessToken());
        QTRY_VERIFY(creds->discovery);
        creds->askFromUserLogout();
        creds->discovery->FakePayloadReply::respond();
        QVERIFY(creds->posts.isEmpty());
        QVERIFY(!account.jobQueue()->isBlocked());
    }

    void testEmptyRefreshToken()
    {
        Account account(QUuid::createUuid(), QStringLiteral("test"), sOpenIdBaseURL);
        auto *creds = new RefreshCredentials(&account);
        creds->_refreshToken.clear();
        QSignalSpy starts(creds, &AbstractCredentials::authenticationStarted);
        QVERIFY(!creds->refreshAccessToken());
        creds->_refreshRetry.start(0);
        QTRY_VERIFY(!creds->_refreshRetry.isActive());
        QCOMPARE(starts.size(), 0);
    }

    void testBasic()
    {
        OAuthTestCase test;
        test.test();
    }


    void testWrongUser()
    {
        struct Test : OAuthTestCase {
            QByteArray tokenReplyPayload() const override {
                // the dummy server provides the user admin
                QJsonDocument jsondata(QJsonObject{{QStringLiteral("access_token"), QStringLiteral("123")},
                    {QStringLiteral("refresh_token"), QStringLiteral("456")}, {QStringLiteral("message_url"), QStringLiteral("owncloud://success")},
                    {QStringLiteral("user_id"), QStringLiteral("wrong_user")}, {QStringLiteral("token_type"), QStringLiteral("Bearer")}});
                return jsondata.toJson();
            }

            void browserReplyFinished() override {
                QCOMPARE(sender(), browserReply.data());
                QCOMPARE(state, TokenAsked);
                browserReply->deleteLater();
                QCOMPARE(QNetworkReply::AuthenticationRequiredError, browserReply->error());
            }

            bool done() const override{
                return true;
            }
        };
        Test test;
        test.test();
    }

    // Test for https://github.com/owncloud/client/pull/6057
    void testCloseBrowserDontCrash()
    {
        struct Test : OAuthTestCase {
            QNetworkReply *tokenReply(QNetworkAccessManager::Operation op, const QNetworkRequest &req, [[maybe_unused]] QIODevice *device) override
            {
                OC_ASSERT(browserReply);
                // simulate the fact that the browser is closing the connection
                browserReply->abort();

                OC_ASSERT(state == BrowserOpened);
                state = TokenAsked;

                auto payload = std::make_unique<QBuffer>();
                payload->setData(tokenReplyPayload());
                return new SlowFakePostReply(op, req, std::move(payload), fakeAm);
            }

            void browserReplyFinished() override
            {
                QCOMPARE(sender(), browserReply.data());
                QCOMPARE(browserReply->error(), QNetworkReply::OperationCanceledError);
                replyToBrowserOk = true;
            }
        } test;
        test.test();
    }

    void testRandomConnections()
    {
        // Test that we can send random garbage to the litening socket and it does not prevent the connection
        struct Test : OAuthTestCase {
            QNetworkReply *createBrowserReply(const QNetworkRequest &request) override {
                QTimer::singleShot(0, this, [this, request] {
                    auto port = request.url().port();
                    state = CustomState;
                    const QVector<QByteArray> payloads = {
                        "GET FOFOFO HTTP 1/1\n\n",
                        "GET /?code=invalie HTTP 1/1\n\n",
                        "GET /?code=xxxxx&bar=fff",
                        QByteArray("\0\0\0", 3),
                        QByteArray("GET \0\0\0 \n\n\n\n\n\0", 14),
                        QByteArray("GET /?code=éléphant\xa5 HTTP\n"),
                        QByteArray("\n\n\n\n"),
                    };
                    for (const auto &x : payloads) {
                        auto socket = new QTcpSocket(this);
                        socket->connectToHost(QStringLiteral("localhost"), port);
                        QVERIFY(socket->waitForConnected());
                        socket->write(x);
                    }

                    // Do the actual request a bit later
                    QTimer::singleShot(100ms, this, [this, request] {
                        QCOMPARE(state, CustomState);
                        state = BrowserOpened;
                        this->OAuthTestCase::createBrowserReply(request);
                    });
               });
               return nullptr;
            }

            QNetworkReply *tokenReply(QNetworkAccessManager::Operation op, const QNetworkRequest &req, QIODevice *device) override
            {
                if (state == CustomState)
                    return new FakeErrorReply{op, req, this, 500};
                return OAuthTestCase::tokenReply(op, req, device);
            }

            void oauthResult(OAuth::Result result, const QString &token, const QString &refreshToken) override
            {
                if (state != CustomState) {
                    return OAuthTestCase::oauthResult(result, token, refreshToken);
                }
                QCOMPARE(result, OAuth::Error);
            }
        } test;
        test.test();
    }

    void testWellKnown() {
        struct Test : OAuthTestCase {
            Test()
            {
                localHost = QStringLiteral("127.0.0.1");
            }

            void openBrowserHook(const QUrl & url) override {
                OC_ASSERT(url.host() == QStringLiteral("auth.example.com"));
                QUrl url2 = url;
                url2.setHost(sOpenIdBaseURL.host());
                OAuthTestCase::openBrowserHook(url2);
            }

            /*
            QNetworkReply *tokenReply(QNetworkAccessManager::Operation op, const QNetworkRequest &request, QIODevice *device) override
            {
                OC_ASSERT(browserReply);
                OC_ASSERT(request.url().toString().startsWith(QStringLiteral("oauthtest://openidserver/token_endpoint")));
                auto req = request;
                req.setUrl(QUrl(request.url().toString().replace(QLatin1String("oauthtest://openidserver/token_endpoint"),
                    sOpenIdBaseURL.toString() + QStringLiteral("/index.php/apps/oauth2/api/v1/token"))));
                return OAuthTestCase::tokenReply(op, req, device);
            }*/
        } test;
        test.test();
    }

    void testWellKnown307() {
        struct Test : OAuthTestCase {
            Test()
            {
                localHost = QStringLiteral("127.0.0.1");
            }

            QNetworkReply *wellKnownReply(QNetworkAccessManager::Operation op, const QNetworkRequest &req) override
            {
                return new FakeErrorReply(op, req, fakeAm, 404);
            }

            void oauthResult(OAuth::Result result, const QString &token, const QString &refreshToken) override
            {
                QCOMPARE(result, OAuth::ErrorIdPUnreachable);
                QCOMPARE(state, StatusPhpState);
                QCOMPARE(token, QStringLiteral(""));
                QCOMPARE(refreshToken, QStringLiteral(""));
            }

            void openBrowserHook(const QUrl & url) override {
                OC_ASSERT(url.host() == QStringLiteral("openidserver"));
                QUrl url2 = url;
                url2.setHost(sOpenIdBaseURL.host());
                OAuthTestCase::openBrowserHook(url2);
            }
        } test;
        test.runTest();
        QTRY_VERIFY(test.gotAuthOk == false);
        QTRY_VERIFY(test.replyToBrowserOk == false);
    }

    void testTimeout()
    {
        struct Test : OAuthTestCase
        {
            QScopedValueRollback<std::chrono::seconds> rollback;

            Test()
                : rollback(AbstractNetworkJob::testingHttpTimeoutOverride, 1s)
            {
                localHost = QStringLiteral("127.0.0.1");
            }


            QNetworkReply *statusPhpReply(QNetworkAccessManager::Operation op, const QNetworkRequest &req) override
            {
                OC_ASSERT(op == QNetworkAccessManager::GetOperation);
                return new FakeHangingReply(op, req, fakeAm);
            }

            void oauthResult(OAuth::Result result, const QString &token, const QString &refreshToken) override
            {
                Q_UNUSED(token);
                Q_UNUSED(refreshToken);

                QCOMPARE(state, StartState);
                QCOMPARE(result, OAuth::Error);
                gotAuthOk = true;
                replyToBrowserOk = true;
            }
        } test;
        test.test();
    }
};


QTEST_MAIN(TestOAuth)
#include "testoauth.moc"
