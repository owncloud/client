/*
 *    This software is in the public domain, furnished "as is", without technical
 *    support, and with no warranty, express or implied, as to its usefulness for
 *    any purpose.
 *
 */
#include "libsync/network/networkjobs/networkjobs.h"

#include "testutils/syncenginetestutils.h"

#include <QBuffer>
#include <QTest>

using namespace OCC;

namespace {

struct BodyAccess
{
    bool happened = false;
    bool bodyAlive = false;
    QByteArray data;
};

/*
 * Models what Qt's HTTP backend does with the request body: the HTTP thread asks for upload
 * data through queued calls on the reply, so the reply reads the body through a raw pointer
 * even after it has been aborted. For a QBuffer Qt reads the buffer's QByteArray directly.
 */
class BodyReadingReply : public FakeReply
{
    Q_OBJECT
public:
    BodyReadingReply(QNetworkAccessManager::Operation op, const QNetworkRequest &request, QIODevice *body, BodyAccess *access)
        : FakeReply(nullptr)
        , _body(body)
        , _bodyGuard(body)
        , _access(access)
    {
        setRequest(request);
        setUrl(request.url());
        setOperation(op);
        open(QIODevice::ReadOnly);
    }

    void abort() override
    {
        FakeReply::abort();
        QMetaObject::invokeMethod(this, &BodyReadingReply::readBody, Qt::QueuedConnection);
    }

    qint64 readData(char *, qint64) override { return 0; }

private:
    void readBody()
    {
        _access->happened = true;
        _access->bodyAlive = !_bodyGuard.isNull();
        if (!_access->bodyAlive) {
            // Qt would read freed memory here.
            return;
        }
        if (auto *buffer = qobject_cast<QBuffer *>(_body)) {
            _access->data = QByteArray(buffer->buffer().constData(), buffer->buffer().size());
        } else {
            _body->seek(0);
            _access->data = _body->readAll();
        }
    }

    QIODevice *_body;
    QPointer<QIODevice> _bodyGuard;
    BodyAccess *_access;
};

// A non-QBuffer device, like the UploadDevice used for file uploads.
class PlainDevice : public QIODevice
{
    Q_OBJECT
public:
    explicit PlainDevice(const QByteArray &data)
        : _data(data)
    {
    }

    qint64 size() const override { return _data.size(); }

protected:
    qint64 readData(char *data, qint64 maxlen) override
    {
        const qint64 len = std::min<qint64>(maxlen, _data.size() - pos());
        std::copy_n(_data.constData() + pos(), len, data);
        return len;
    }
    qint64 writeData(const char *, qint64) override { return -1; }

private:
    QByteArray _data;
};

}

class TestNetworkJobs : public QObject
{
    Q_OBJECT

private:
    // Start an upload, delete the job while the reply is still running and let the reply read
    // the body afterwards, as Qt's HTTP thread does.
    void deleteJobDuringUpload(const std::function<SimpleNetworkJob *(Account *)> &makeJob, const QByteArray &expectedBody)
    {
        FakeFolder fakeFolder{FileInfo{}};
        BodyAccess access;
        QPointer<QNetworkReply> reply;
        fakeFolder.setServerOverride([&](QNetworkAccessManager::Operation op, const QNetworkRequest &request, QIODevice *outgoingData) -> QNetworkReply * {
            if (outgoingData) {
                reply = new BodyReadingReply(op, request, outgoingData, &access);
                return reply;
            }
            return nullptr;
        });

        auto *job = makeJob(fakeFolder.account());
        job->start();
        QVERIFY(reply);
        QVERIFY(reply->isRunning());

        delete job;
        QVERIFY(!access.happened);

        QCoreApplication::sendPostedEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

        QVERIFY(access.happened);
        QVERIFY(access.bodyAlive);
        QCOMPARE(access.data, expectedBody);
        // the reply took the body with it
        QVERIFY(!reply);
    }

private Q_SLOTS:
    void testDeviceBodyOutlivesJob()
    {
        const QByteArray payload = QByteArrayLiteral("file content");
        deleteJobDuringUpload(
            [&](Account *account) {
                auto *device = new PlainDevice(payload);
                device->open(QIODevice::ReadOnly);
                return new SimpleNetworkJob(account, account->davUrl(), QStringLiteral("A/a1"), "PATCH", device);
            },
            payload);
    }

    void testByteArrayBodyOutlivesJob()
    {
        const QByteArray payload = QByteArrayLiteral("{\"key\": \"value\"}");
        deleteJobDuringUpload(
            [&](Account *account) { return new SimpleNetworkJob(account, account->davUrl(), QStringLiteral("A/a1"), "POST", QByteArray(payload)); }, payload);
    }

    // A job that waits for a retry still needs its body, even if its old reply is destroyed
    // meanwhile, for example together with the access manager when the credentials change.
    void testBodySurvivesReplyWhileJobLives()
    {
        FakeFolder fakeFolder{FileInfo{}};
        BodyAccess access;
        QPointer<QNetworkReply> reply;
        fakeFolder.setServerOverride([&](QNetworkAccessManager::Operation op, const QNetworkRequest &request, QIODevice *outgoingData) -> QNetworkReply * {
            if (outgoingData) {
                reply = new BodyReadingReply(op, request, outgoingData, &access);
                return reply;
            }
            return nullptr;
        });

        auto *device = new PlainDevice(QByteArrayLiteral("file content"));
        device->open(QIODevice::ReadOnly);
        QPointer<QIODevice> body(device);
        auto *job = new SimpleNetworkJob(fakeFolder.account(), fakeFolder.account()->davUrl(), QStringLiteral("A/a1"), "PATCH", device);
        job->start();
        QVERIFY(reply);

        delete reply.data();
        QVERIFY(body);

        delete job;
        QVERIFY(!body);
    }
};

QTEST_GUILESS_MAIN(TestNetworkJobs)
#include "testnetworkjobs.moc"
