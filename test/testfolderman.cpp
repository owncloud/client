/*
 *    This software is in the public domain, furnished "as is", without technical
 *    support, and with no warranty, express or implied, as to its usefulness for
 *    any purpose.
 *
 */

#include <qglobal.h>
#include <QTemporaryDir>
#include <QtTest>

#include "accountmanager.h"
#include "accountstate.h"
#include "common/utility.h"
#include "connectionvalidator.h"
#include "folderman.h"
#include "graphapi/spacesmanager.h"

#include "common/vfs.h"
#include "guiutility.h"
#include "testutils/testutils.h"

#include <syncenginetestutils.h>

#ifndef Q_OS_WIN
#include <unistd.h>
#else
#include "common/utility_win.h"
#endif

using namespace OCC;


class TestFolderMan: public QObject
{
    Q_OBJECT
private Q_SLOTS:
    /*
     * Note: this is only meant for folders/spaces, not `SpacesSyncRoot` testing! That is done in `testSpacesSyncRootAndFolderCreation`.
     */
    void testCheckPathValidityForNewFolder()
    {
#ifdef Q_OS_WIN
        QNtfsPermissionCheckGuard ntfs_perm;
#endif
        auto dir = TestUtils::createTempDir();
        QVERIFY(dir.isValid());
        QDir dir2(dir.path());
        QVERIFY(dir2.mkpath(QStringLiteral("sub/ownCloud1/folder/f")));
        QVERIFY(dir2.mkpath(QStringLiteral("ownCloud2")));
        QVERIFY(dir2.mkpath(QStringLiteral("sub/free")));
        QVERIFY(dir2.mkpath(QStringLiteral("free2/sub")));
        {
            QFile f(dir.path() + QStringLiteral("/sub/file.txt"));
            f.open(QFile::WriteOnly);
            f.write("hello");
        }
        QString dirPath = dir2.canonicalPath();

        auto newAccountState = createDummyAccount();

        FolderMan *folderman = TestUtils::folderMan();
        QCOMPARE(folderman, FolderMan::instance());
        QVERIFY(folderman->addFolder(
            newAccountState.get(), TestUtils::createDummyFolderDefinition(newAccountState->account(), dirPath + QStringLiteral("/sub/ownCloud1"))));
        QVERIFY(folderman->addFolder(
            newAccountState.get(), TestUtils::createDummyFolderDefinition(newAccountState->account(), dirPath + QStringLiteral("/ownCloud2"))));

        const auto type = FolderMan::NewFolderType::SpacesFolder;
        const QUuid uuid = newAccountState->account()->uuid();

        QCOMPARE(folderman->checkPathValidity(dirPath + QStringLiteral("/sub/free"), type, uuid), QString());
        QCOMPARE(folderman->checkPathValidity(dirPath + QStringLiteral("/free2/"), type, uuid), QString());
        // Not an existing directory -> Ok
        QCOMPARE(folderman->checkPathValidity(dirPath + QStringLiteral("/sub/bliblablu"), type, uuid), QString());
        QCOMPARE(folderman->checkPathValidity(dirPath + QStringLiteral("/sub/free/bliblablu"), type, uuid), QString());

        // A file -> Error
        QVERIFY(!folderman->checkPathValidity(dirPath + QStringLiteral("/sub/file.txt"), type, uuid).isNull());

        // The following both fail because they refer to the same account
        QVERIFY(!folderman->checkPathValidity(dirPath + QStringLiteral("/sub/ownCloud1"), type, uuid).isNull());
        QVERIFY(!folderman->checkPathValidity(dirPath + QStringLiteral("/ownCloud2/"), type, uuid).isNull());

        QVERIFY(!folderman->checkPathValidity(dirPath, type, uuid).isNull());
        QVERIFY(!folderman->checkPathValidity(dirPath + QStringLiteral("/sub/ownCloud1/folder"), type, uuid).isNull());
        QVERIFY(!folderman->checkPathValidity(dirPath + QStringLiteral("/sub/ownCloud1/folder/f"), type, uuid).isNull());

#ifndef Q_OS_WIN // no links on windows, no permissions
        // make a bunch of links
        QVERIFY(QFile::link(dirPath + QStringLiteral("/sub/free"), dirPath + QStringLiteral("/link1")));
        QVERIFY(QFile::link(dirPath + QStringLiteral("/sub"), dirPath + QStringLiteral("/link2")));
        QVERIFY(QFile::link(dirPath + QStringLiteral("/sub/ownCloud1"), dirPath + QStringLiteral("/link3")));
        QVERIFY(QFile::link(dirPath + QStringLiteral("/sub/ownCloud1/folder"), dirPath + QStringLiteral("/link4")));

        // Ok
        QVERIFY(folderman->checkPathValidity(dirPath + QStringLiteral("/link1"), type, uuid).isNull());
        QVERIFY(folderman->checkPathValidity(dirPath + QStringLiteral("/link2/free"), type, uuid).isNull());

        // Not Ok
        QVERIFY(!folderman->checkPathValidity(dirPath + QStringLiteral("/link2"), type, uuid).isNull());

        // link 3 points to an existing sync folder. To make it fail, the account must be the same
        QVERIFY(!folderman->checkPathValidity(dirPath + QStringLiteral("/link3"), type, uuid).isNull());

        QVERIFY(!folderman->checkPathValidity(dirPath + QStringLiteral("/link4"), type, uuid).isNull());
        QVERIFY(!folderman->checkPathValidity(dirPath + QStringLiteral("/link3/folder"), type, uuid).isNull());

        // test some non existing sub path (error)
        QVERIFY(!folderman->checkPathValidity(dirPath + QStringLiteral("/sub/ownCloud1/some/sub/path"), type, uuid).isNull());
        QVERIFY(!folderman->checkPathValidity(dirPath + QStringLiteral("/ownCloud2/blublu"), type, uuid).isNull());
        QVERIFY(!folderman->checkPathValidity(dirPath + QStringLiteral("/sub/ownCloud1/folder/g/h"), type, uuid).isNull());
        QVERIFY(!folderman->checkPathValidity(dirPath + QStringLiteral("/link3/folder/neu_folder"), type, uuid).isNull());

        // Subfolder of links
        QVERIFY(folderman->checkPathValidity(dirPath + QStringLiteral("/link1/subfolder"), type, uuid).isNull());
        QVERIFY(folderman->checkPathValidity(dirPath + QStringLiteral("/link2/free/subfolder"), type, uuid).isNull());

        if (getuid() != 0) {
            // Should not have the rights
            QVERIFY(!folderman->checkPathValidity(QStringLiteral("/"), type, uuid).isNull());
            QVERIFY(!folderman->checkPathValidity(QStringLiteral("/usr/bin/somefolder"), type, uuid).isNull());
        }
#endif

        if (Utility::isWindows()) { // drive-letter tests
            if (!QFileInfo::exists("v:/")) {
                QVERIFY(!folderman->checkPathValidity(QStringLiteral("v:"), type, uuid).isNull());
                QVERIFY(!folderman->checkPathValidity(QStringLiteral("v:/"), type, uuid).isNull());
                QVERIFY(!folderman->checkPathValidity(QStringLiteral("v:/foo"), type, uuid).isNull());
            }
            if (QFileInfo(QStringLiteral("c:/")).isWritable()) {
                QVERIFY(folderman->checkPathValidity(QStringLiteral("c:"), type, uuid).isNull());
                QVERIFY(folderman->checkPathValidity(QStringLiteral("c:/"), type, uuid).isNull());
                QVERIFY(folderman->checkPathValidity(QStringLiteral("c:/foo"), type, uuid).isNull());
            }
        }

        // Invalid paths
        QVERIFY(!folderman->checkPathValidity({}, type, uuid).isNull());


        // REMOVE ownCloud2 from the filesystem, but keep a folder sync'ed to it.
        QDir(dirPath + QStringLiteral("/ownCloud2/")).removeRecursively();
        QVERIFY(!folderman->checkPathValidity(dirPath + QStringLiteral("/ownCloud2/blublu"), type, uuid).isNull());
        QVERIFY(!folderman->checkPathValidity(dirPath + QStringLiteral("/ownCloud2/sub/subsub/sub"), type, uuid).isNull());

        { // check for rejection of a directory with `.sync_*.db`
            QVERIFY(dir2.mkpath(QStringLiteral("db-check1")));
            QVERIFY(folderman->checkPathValidity(dirPath + QStringLiteral("/db-check1"), type, uuid).isNull());
            QFile f(dirPath + QStringLiteral("/db-check1/.sync_something.db"));
            QVERIFY(f.open(QFile::Truncate | QFile::WriteOnly));
            f.close();
            QVERIFY(QFileInfo::exists(dirPath + QStringLiteral("/db-check1/.sync_something.db")));
            QVERIFY(!folderman->checkPathValidity(dirPath + QStringLiteral("/db-check1"), type, uuid).isNull());
        }

        { // check for rejection of a directory with `._sync_*.db`
            QVERIFY(dir2.mkpath(QStringLiteral("db-check2")));
            QVERIFY(folderman->checkPathValidity(dirPath + QStringLiteral("/db-check2"), type, uuid).isNull());
            QFile f(dirPath + QStringLiteral("/db-check2/._sync_something.db"));
            QVERIFY(f.open(QFile::Truncate | QFile::WriteOnly));
            f.close();
            QVERIFY(QFileInfo::exists(dirPath + QStringLiteral("/db-check2/._sync_something.db")));
            QVERIFY(!folderman->checkPathValidity(dirPath + QStringLiteral("/db-check2"), type, uuid).isNull());
        }
    }

    /*
     * Note: this is only meant for folders/spaces, not `SpacesSyncRoot` testing! That is done in `testSpacesSyncRootAndFolderCreation`.
     */
    void testFindGoodPathForNewSyncFolder()
    {
        // SETUP

        auto dir = TestUtils::createTempDir();
        QVERIFY(dir.isValid());
        QDir dir2(dir.path());

        // Folder in config and on disk:
        // todo: where is this added "to the config" and what is the "config" we are even talking about here?
        QVERIFY(dir2.mkpath(QStringLiteral("sub/ownCloud1/folder/f")));
        // Folders only on disk, not in configuration:
        QVERIFY(dir2.mkpath(QStringLiteral("ownCloud")));
        QVERIFY(dir2.mkpath(QStringLiteral("ownCloud2")));
        QVERIFY(dir2.mkpath(QStringLiteral("ownCloud2/foo")));
        QVERIFY(dir2.mkpath(QStringLiteral("sub/free")));
        QVERIFY(dir2.mkpath(QStringLiteral("free2/sub")));
        QString dirPath = dir2.canonicalPath();

        auto newAccountState = createDummyAccount();

        FolderMan *folderman = TestUtils::folderMan();

        // todo: addFolder needs to be made private to FolderMan because there are other important impls "around" it depending on how the folder
        // is being created.
        // The only reason it's not currently private is because it's used in the tests, which is dubious.
        // AT THE VERY LEAST, the folder needs to exist on disk *before* calling addFolder and with new refactoring, addFolder will fail if that is not the case
        // historically, calling addFolder without an existing local dir resulted in a hideously broken Folder instance that is just waiting to crash ;)
        QVERIFY(dir2.mkpath(QStringLiteral("sub/ownCloud/")));
        QVERIFY(folderman->addFolder(
            newAccountState.get(), TestUtils::createDummyFolderDefinition(newAccountState->account(), dirPath + QStringLiteral("/sub/ownCloud/"))));

        QVERIFY(dir2.mkpath(QStringLiteral("ownCloud (2)/")));
        QVERIFY(folderman->addFolder(
            newAccountState.get(), TestUtils::createDummyFolderDefinition(newAccountState->account(), dirPath + QStringLiteral("/ownCloud (2)/"))));

        // Test todo: verify that addFolder with path that has no existing local folder fails, and do some findGoodPathForNewSyncFolder tests around
        // that too? With new updates, the folder will not be created, hence will not exist in the FolderMan folder container(s) which does change
        // the results of the function under test, afaik

        // TEST
        const auto folderType = FolderMan::NewFolderType::SpacesFolder;
        const auto uuid = newAccountState->account()->uuid();

        QCOMPARE(folderman->findGoodPathForNewSyncFolder(dirPath, QStringLiteral("oc"), folderType, uuid), dirPath + QStringLiteral("/oc"));
        QCOMPARE(folderman->findGoodPathForNewSyncFolder(dirPath, QStringLiteral("ownCloud"), folderType, uuid), dirPath + QStringLiteral("/ownCloud (3)"));
        QCOMPARE(folderman->findGoodPathForNewSyncFolder(dirPath, QStringLiteral("ownCloud2"), folderType, uuid), dirPath + QStringLiteral("/ownCloud2 (2)"));
        QCOMPARE(
            folderman->findGoodPathForNewSyncFolder(dirPath, QStringLiteral("ownCloud (2)"), folderType, uuid), dirPath + QStringLiteral("/ownCloud (2) (2)"));
        QCOMPARE(
            folderman->findGoodPathForNewSyncFolder(dirPath, QStringLiteral("ownCloud2/foo"), folderType, uuid), dirPath + QStringLiteral("/ownCloud2_foo"));
        QCOMPARE(
            folderman->findGoodPathForNewSyncFolder(dirPath, QStringLiteral("ownCloud2/bar"), folderType, uuid), dirPath + QStringLiteral("/ownCloud2_bar"));
        QCOMPARE(folderman->findGoodPathForNewSyncFolder(dirPath, QStringLiteral("sub"), folderType, uuid), dirPath + QStringLiteral("/sub (2)"));

        // REMOVE ownCloud2 from the filesystem, but keep a folder sync'ed to it.
        // We should still not suggest this folder as a new folder.
        // todo: add a verify here to check if the folder exists in the first place before removing it
        QDir(dirPath + QStringLiteral("/ownCloud (2)/")).removeRecursively();
        QCOMPARE(folderman->findGoodPathForNewSyncFolder(dirPath, QStringLiteral("ownCloud"), folderType, uuid), dirPath + QStringLiteral("/ownCloud (3)"));
        QCOMPARE(folderman->findGoodPathForNewSyncFolder(dirPath, QStringLiteral("ownCloud2"), folderType, uuid),
            QString(dirPath + QStringLiteral("/ownCloud2 (2)")));
        QCOMPARE(folderman->findGoodPathForNewSyncFolder(dirPath, QStringLiteral("ownCloud (2)"), folderType, uuid),
            QString(dirPath + QStringLiteral("/ownCloud (2) (2)")));

        // make sure people can't do evil stuff
        QCOMPARE(
            folderman->findGoodPathForNewSyncFolder(dirPath, QStringLiteral("../../../Bo/b"), folderType, uuid), QString(dirPath + QStringLiteral("/___Bo_b")));

        // normalise the name
        QCOMPARE(folderman->findGoodPathForNewSyncFolder(dirPath, QStringLiteral("            Bo:*<>!b          "), folderType, uuid),
            QString(dirPath + QStringLiteral("/Bo____!b")));
    }

    // A folder whose Folder object can't be built, for instance because its vfs plugin is missing,
    // must be refused without a crash.
    void testAddFolderFailsWithoutVfsPlugin()
    {
        if (VfsPluginManager::instance().isVfsPluginAvailable(Vfs::WindowsCfApi)) {
            QSKIP("The test needs a vfs mode without a plugin, but this build has the WindowsCfApi plugin");
        }

        auto dir = TestUtils::createTempDir();
        QVERIFY(dir.isValid());
        QDir dir2(dir.path());
        QVERIFY(dir2.mkpath(QStringLiteral("noplugin")));
        const QString path = dir2.canonicalPath() + QStringLiteral("/noplugin");

        auto newAccountState = createDummyAccount();
        auto definition = TestUtils::createDummyFolderDefinition(newAccountState->account(), path);
        definition.setVirtualFilesMode(Vfs::WindowsCfApi);

        FolderMan *folderman = TestUtils::folderMan();
        QVERIFY(!folderman->addFolder(newAccountState.get(), definition));
        QVERIFY(!folderman->folder(newAccountState->account()->uuid(), definition.spaceId()));
    }

    void testSpacesSyncRootAndFolderCreation()
    {
        const QString someDeepPath = "/Some/Deep/Path";

        auto dir = TestUtils::createTempDir();
        QVERIFY(dir.isValid());
        QDir dir2(dir.path());

        // Create a sync root for another account
        QVERIFY(dir2.mkpath(QStringLiteral("AnotherSpacesSyncRoot") + someDeepPath));
        const auto anotherUuid = QUuid::createUuid();
        Utility::markDirectoryAsSyncRoot(dir2.filePath(QStringLiteral("AnotherSpacesSyncRoot")), anotherUuid);

        FolderMan *folderman = TestUtils::folderMan();
        QCOMPARE(folderman, FolderMan::instance());

        QString dirPath = dir2.canonicalPath();
        const auto ourUuid = QUuid::createUuid();

        // Spaces Sync Root in another Spaces Sync Root should fail
        QVERIFY(!folderman->checkPathValidity(
            dirPath + QStringLiteral("/AnotherSpacesSyncRoot/OurSpacesSyncRoot"), FolderMan::NewFolderType::SpacesSyncRoot, ourUuid)
                .isNull());
        // Also deep inside
        QVERIFY(!folderman->checkPathValidity(
            dirPath + QStringLiteral("/AnotherSpacesSyncRoot") + someDeepPath + "/OurSpacesSyncRoot", FolderMan::NewFolderType::SpacesSyncRoot, ourUuid)
                .isNull());
        // Spaces Sync Root one level up should be fine
        QVERIFY(folderman->checkPathValidity(dirPath + QStringLiteral("/OurSpacesSyncRoot"), FolderMan::NewFolderType::SpacesSyncRoot, ourUuid).isNull());

        // Create the sync root so we can test Spaces Folder creation below
        QVERIFY(dir2.mkpath(QStringLiteral("OurSpacesSyncRoot")));
        Utility::markDirectoryAsSyncRoot(dir2.filePath(QStringLiteral("OurSpacesSyncRoot")), ourUuid);

        // A folder for a Space in a sync root for another account should fail
        QVERIFY(
            !folderman->checkPathValidity(dirPath + QStringLiteral("/AnotherSpacesSyncRoot/OurSpacesFolder"), FolderMan::NewFolderType::SpacesFolder, ourUuid)
                .isNull());
        // Also deep inside
        QVERIFY(!folderman->checkPathValidity(
            dirPath + QStringLiteral("/AnotherSpacesSyncRoot") + someDeepPath + "/OurSpacesFolder", FolderMan::NewFolderType::SpacesFolder, ourUuid)
                .isNull());
        // But in our sync root that should just be fine
        QVERIFY(folderman->checkPathValidity(dirPath + QStringLiteral("/OurSpacesSyncRoot/OurSpacesFolder"), FolderMan::NewFolderType::SpacesFolder, ourUuid)
                .isNull());
    }

    /*
     * A folder restored from the config is unavailable until the spaces manager knows its space. If the account connects before the
     * drives reply arrives, scheduling on connect skips the folder, so it has to be scheduled once its space shows up.
     */
    void testFolderIsScheduledWhenItsSpaceArrivesAfterConnect()
    {
        auto dir = TestUtils::createTempDir();
        QVERIFY(dir.isValid());
        QDir localDir(dir.path());
        // created while the client was not running, so the folder watcher never reports it
        QVERIFY(localDir.mkpath(QStringLiteral("Folder1")));

        FolderMan *folderman = TestUtils::folderMan();
        folderman->setSyncEnabled(true);

        auto *fakeAm = new FakeAM(FileInfo{}, nullptr);
        auto *acc = new Account(QUuid::createUuid(), QStringLiteral("admin"), QUrl(QStringLiteral("http://localhost/owncloud")));
        acc->setCredentials(new FakeCredentials(acc, fakeAm, acc));
        acc->setDavDisplayName(QStringLiteral("fakename") + acc->uuid().toString(QUuid::WithoutBraces));
        acc->setCapabilities({acc->url(), TestUtils::testCapabilities()});

        const QString spaceId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        // the definition drops the trailing slash of the dav url; Folder::webDavUrl() asserts that the space url matches it
        FolderDefinition definition(acc->davUrl(), spaceId, QStringLiteral("Personal"));
        definition.setLocalPath(localDir.canonicalPath());
        definition.setJournalPath(SyncJournalDb::makeDbName(definition.localPath()));
        const QJsonObject drive{{QStringLiteral("id"), spaceId}, {QStringLiteral("driveType"), QStringLiteral("personal")},
            {QStringLiteral("name"), QStringLiteral("Personal")},
            {QStringLiteral("root"),
                QJsonObject{{QStringLiteral("id"), spaceId}, {QStringLiteral("eTag"), QStringLiteral("1")},
                    {QStringLiteral("webDavUrl"), definition.webDavUrl().toString()}}}};
        const QByteArray drivesReply = QJsonDocument(QJsonObject{{QStringLiteral("value"), QJsonArray{drive}}}).toJson();
        // hold the drives back until the account is connected, like the delayed reply in the GUI test run
        auto serveDrives = std::make_shared<bool>(false);
        fakeAm->setOverride(
            [serveDrives, drivesReply, fakeAm](QNetworkAccessManager::Operation op, const QNetworkRequest &request, QIODevice *) -> QNetworkReply * {
                if (request.url().path().endsWith(QLatin1String("/graph/v1.0/me/drives"))) {
                    if (!*serveDrives) {
                        return new FakeErrorReply(op, request, fakeAm, 503);
                    }
                    return new FakePayloadReply(op, request, drivesReply, fakeAm);
                }
                return nullptr;
            });

        TestUtils::TestUtilsPrivate::AccountStateRaii accountState(
            AccountManager::instance()->addAccount(acc), &TestUtils::TestUtilsPrivate::accountStateDeleter);

        Folder *folder = folderman->addFolder(accountState.get(), definition);
        QVERIFY(folder);
        // what addFoldersFromConfigByAccount does while the spaces manager is still empty
        folder->setAvailable(folder->space() != nullptr);
        QVERIFY(!folder->isAvailable());
        folderman->setUpInitialSpaces(accountState.get());

        QSignalSpy syncStarted(folder, &Folder::syncStarted);
        QSignalSpy syncFinished(folder, &Folder::syncFinished);
        QTRY_VERIFY(folder->isReady());
        // FakeCredentials never fetch, so report the connection validator result directly
        QVERIFY(QMetaObject::invokeMethod(accountState.get(), "slotConnectionValidatorResult", Qt::DirectConnection,
            Q_ARG(OCC::ConnectionValidator::Status, ConnectionValidator::Connected), Q_ARG(QStringList, {})));
        QVERIFY(accountState->isConnected());
        QVERIFY(!folder->canSync());
        QCOMPARE(syncStarted.count(), 0);

        *serveDrives = true;
        // SpacesManager::refresh() is private; its refresh timer is what fetches the drives again
        auto *refreshTimer = acc->spacesManager()->findChild<QTimer *>();
        QVERIFY(refreshTimer);
        refreshTimer->start(0);
        QTRY_VERIFY(folder->isAvailable());
        refreshTimer->stop();

        QTRY_VERIFY(!syncFinished.isEmpty());
        QVERIFY(fakeAm->currentRemoteState().find(QStringLiteral("Folder1")));

        // removing the account only schedules the folder for deletion; its folder watcher has to be gone before the temp dir is deleted
        const QPointer<Folder> folderGuard(folder);
        accountState.reset();
        QTRY_VERIFY(folderGuard.isNull());
    }
};

QTEST_GUILESS_MAIN(TestFolderMan)
#include "testfolderman.moc"
