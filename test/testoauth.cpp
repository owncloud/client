/*
 *    This software is in the public domain, furnished "as is", without technical
 *    support, and with no warranty, express or implied, as to its usefulness for
 *    any purpose.
 *
 */

#include <QtTest/QtTest>
#include <QDesktopServices>

#include "common/asserts.h"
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

    // what the client sent, for the tests to inspect
    QUrl browserUrl;
    QByteArray tokenRequestAuthorization;
    QUrlQuery tokenRequestBody;

    virtual OpenIdConfig openIdConfig() const { return AppConfig().openIdConfig(); }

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

        auto out = std::make_unique<AccountBasedOAuth>(account, openIdConfig(), nullptr);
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
        browserUrl = url;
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

    virtual QNetworkReply *tokenReply(QNetworkAccessManager::Operation op, const QNetworkRequest &req, QIODevice *device)
    {
        tokenRequestAuthorization = req.rawHeader("Authorization");
        // peek: the HTTP logger reads the body after us
        tokenRequestBody = QUrlQuery(QString::fromUtf8(device->peek(device->bytesAvailable())));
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

// The discovery document of a Microsoft Entra ID tenant, as infinite.owncloud.com serves it: it lists client_secret_basic even for
// public clients, and has no prompt_values_supported.
class EntraTestCase : public OAuthTestCase
{
public:
    static inline const QString clientId = QStringLiteral("00000000-1111-2222-3333-444444444444");
    QString clientSecret;
    QString prompt;
    QJsonArray promptValuesSupported;
    QJsonArray authMethodsSupported{QStringLiteral("client_secret_post"), QStringLiteral("private_key_jwt"), QStringLiteral("client_secret_basic"),
        QStringLiteral("self_signed_tls_client_auth")};

    EntraTestCase(const QString &clientSecret_, const QString &prompt_)
        : clientSecret(clientSecret_)
        , prompt(prompt_)
    {
        _expectedClientId = clientId;
    }

    OpenIdConfig openIdConfig() const override
    {
        return OpenIdConfig(clientId, clientSecret, {0}, QStringLiteral("openid offline_access email profile"), prompt);
    }

    QNetworkReply *wellKnownReply(QNetworkAccessManager::Operation op, const QNetworkRequest &req) override
    {
        OC_ASSERT(op == QNetworkAccessManager::GetOperation);
        QJsonObject data{
            {QStringLiteral("authorization_endpoint"), sOpenIdAuthURL.toString()},
            {QStringLiteral("token_endpoint"), QStringLiteral("oauthtest://openidserver/token_endpoint")},
            {QStringLiteral("token_endpoint_auth_methods_supported"), authMethodsSupported},
        };
        if (!promptValuesSupported.isEmpty()) {
            data.insert(QStringLiteral("prompt_values_supported"), promptValuesSupported);
        }
        return new FakePayloadReply(op, req, QJsonDocument(data).toJson(), fakeAm);
    }

    QString sentPrompt() const { return QUrlQuery(browserUrl).queryItemValue(QStringLiteral("prompt"), QUrl::FullyDecoded); }
    bool sentPromptParameter() const { return QUrlQuery(browserUrl).hasQueryItem(QStringLiteral("prompt")); }
};

class TestOAuth: public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void testBasic()
    {
        OAuthTestCase test;
        test.test();
    }


    void testConfidentialClientPost()
    {
        OAuthTestCase test;
        test.test();
        // the default discovery only lists client_secret_post
        QVERIFY(test.tokenRequestAuthorization.isEmpty());
        QCOMPARE(test.tokenRequestBody.queryItemValue(QStringLiteral("client_id")), Theme::instance()->oauthClientId());
        QCOMPARE(test.tokenRequestBody.queryItemValue(QStringLiteral("client_secret")), Theme::instance()->oauthClientSecret());
    }

    void testConfidentialClientBasic()
    {
        EntraTestCase test(QStringLiteral("secret"), QStringLiteral("select_account"));
        test.test();
        QCOMPARE(test.tokenRequestAuthorization, "Basic " + QByteArray(EntraTestCase::clientId.toUtf8() + ":secret").toBase64());
        QVERIFY(!test.tokenRequestBody.hasQueryItem(QStringLiteral("client_secret")));
    }

    void testConfidentialClientNeverDropsTheSecret()
    {
        // a client with a secret has to authenticate, even if the IdP only lists none
        EntraTestCase test(QStringLiteral("secret"), QStringLiteral("select_account"));
        test.authMethodsSupported = QJsonArray{QStringLiteral("none")};
        test.test();
        QVERIFY(test.tokenRequestAuthorization.isEmpty());
        QCOMPARE(test.tokenRequestBody.queryItemValue(QStringLiteral("client_id")), EntraTestCase::clientId);
        QCOMPARE(test.tokenRequestBody.queryItemValue(QStringLiteral("client_secret")), QStringLiteral("secret"));
    }

    // https://github.com/owncloud/client/issues/12613
    void testPublicClient()
    {
        EntraTestCase test({}, QStringLiteral("select_account"));
        test.test();
        QVERIFY(test.tokenRequestAuthorization.isEmpty());
        QCOMPARE(test.tokenRequestBody.queryItemValue(QStringLiteral("client_id")), EntraTestCase::clientId);
        QVERIFY(!test.tokenRequestBody.hasQueryItem(QStringLiteral("client_secret")));
        QCOMPARE(test.sentPrompt(), QStringLiteral("select_account"));
    }

    void testPublicClientRefresh()
    {
        struct Test : EntraTestCase {
            using EntraTestCase::EntraTestCase;

            QNetworkReply *tokenReply(QNetworkAccessManager::Operation op, const QNetworkRequest &req, QIODevice *device) override
            {
                // a refresh asks for the token right after the .well-known request, without a browser
                OC_ASSERT(state == StatusPhpState);
                state = BrowserOpened;
                return EntraTestCase::tokenReply(op, req, device);
            }
        } test({}, QStringLiteral("select_account"));

        test.oauth = test.prepareOauth();
        QSignalSpy refreshed(test.oauth.get(), &AccountBasedOAuth::refreshFinished);
        test.oauth->refreshAuthentication(QStringLiteral("old-refresh-token"));
        QVERIFY(refreshed.wait());
        QCOMPARE(refreshed.first().at(0).toString(), QStringLiteral("123"));
        QCOMPARE(refreshed.first().at(1).toString(), QStringLiteral("456"));

        QVERIFY(test.tokenRequestAuthorization.isEmpty());
        QCOMPARE(test.tokenRequestBody.queryItemValue(QStringLiteral("grant_type")), QStringLiteral("refresh_token"));
        QCOMPARE(test.tokenRequestBody.queryItemValue(QStringLiteral("refresh_token")), QStringLiteral("old-refresh-token"));
        QCOMPARE(test.tokenRequestBody.queryItemValue(QStringLiteral("client_id")), EntraTestCase::clientId);
        QVERIFY(!test.tokenRequestBody.hasQueryItem(QStringLiteral("client_secret")));
    }

    void testPrompt_data()
    {
        QTest::addColumn<QString>("configured");
        QTest::addColumn<QJsonArray>("supported");
        QTest::addColumn<QString>("expected"); // empty: no prompt parameter

        const QJsonArray notAdvertised;
        QTest::newRow("single value") << QStringLiteral("consent") << notAdvertised << QStringLiteral("consent");
        QTest::newRow("login is kept") << QStringLiteral("login") << notAdvertised << QStringLiteral("login");
        QTest::newRow("empty is left out") << QString() << notAdvertised << QString();
        QTest::newRow("unknown is ignored") << QStringLiteral("bogus") << notAdvertised << QString();
        QTest::newRow("none is ignored") << QStringLiteral("none consent") << notAdvertised << QStringLiteral("consent");
        QTest::newRow("filtered by the IdP") << QStringLiteral("select_account consent")
                                             << QJsonArray{QStringLiteral("none"), QStringLiteral("consent"), QStringLiteral("unknown_value")}
                                             << QStringLiteral("consent");
    }

    void testPrompt()
    {
        QFETCH(QString, configured);
        QFETCH(QJsonArray, supported);
        QFETCH(QString, expected);

        EntraTestCase test({}, configured);
        test.promptValuesSupported = supported;
        test.test();
        QCOMPARE(test.sentPromptParameter(), !expected.isEmpty());
        QCOMPARE(test.sentPrompt(), expected);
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
