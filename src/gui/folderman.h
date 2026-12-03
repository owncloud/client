/*
 * Copyright (C) by Klaas Freitag <freitag@owncloud.com>
 *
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


#pragma once

#include "gui/owncloudguilib.h"

#include "common/result.h"
#include "folder.h"
#include "scheduling/syncscheduler.h"

#include <QList>
#include <QObject>

namespace OCC {

class FolderMan;
namespace TestUtils {
    // prototype for test friend
    FolderMan *folderMan();
}

class Application;
class SyncResult;
class SocketApi;
class LockWatcher;

/**
 * @brief Return object for Folder::trayOverallStatus.
 * @ingroup gui
 */
class TrayOverallStatusResult
{
public:
    QDateTime lastSyncDone;

    void addResult(Folder *f);
    const SyncResult &overallStatus() const;

private:
    SyncResult _overallStatus;
};


/**
 * @brief The FolderMan class
 * @ingroup gui
 *
 * The FolderMan knows about all loaded folders and is responsible for
 * scheduling them when necessary.
 *
 * A folder is scheduled if:
 * - The configured force-sync-interval has expired
 *   (_timeScheduler and slotScheduleFolderByTime())
 *
 * - A folder watcher receives a notification about a file change
 *   (_folderWatchers and Folder::slotWatchedPathsChanged())
 *
 * - The folder etag on the server has changed
 *   (_etagPollTimer)
 *
 * - The locks of a monitored file are released
 *   (_lockWatcher and slotWatchedFileUnlocked())
 *
 * - There was a sync error or a follow-up sync is requested
 *   (_timeScheduler and slotScheduleFolderByTime()
 *    and Folder::slotSyncFinished())
 */
class OWNCLOUDGUI_EXPORT FolderMan : public QObject
{
    Q_OBJECT
public:
    /**
     * For a new folder, the type guides what kind of checks are done to ensure the new folder is not embedded in an existing one.
     * Or in case of a space folder, that if the new folder is in a Space sync root, it is the sync root of the same account.
     */
    enum class NewFolderType {
        SpacesSyncRoot,
        SpacesFolder,
    };

    /**
     * Why setupFoldersFromConfig() refused to load the configured folders.
     */
    struct SetupFoldersError
    {
        enum class Reason {
            /// a folder's database was written by a newer client
            Downgrade,
            /// the vfs plugin for a folder's virtual files mode can't be loaded
            VfsPluginMissing,
        };
        Reason reason;
        /// the mode whose plugin is missing, for Reason::VfsPluginMissing
        Vfs::Mode vfsMode = Vfs::Off;
    };

    // Refactoring todo: why does this duplicate most of the folder definition?
    struct SyncConnectionDescription
    {
        /***
-         * The WebDAV URL for the sync connection.
         */
        QUrl davUrl;

        /***
         * The id of the space or empty in case of ownCloud 10.
         */
        QString spaceId;

        /***
         * The local folder used for the sync.
         */
        QString localPath;

        /***
         * The relative remote path
         */
        QString remotePath;

        /***
         * The Space name to display in the list of folders or an empty string.
         */
        QString displayName;

        /***
         * Wether to use virtual files.
         */
        bool useVirtualFiles;

        uint32_t sortPriority;

        QSet<QString> selectiveSyncBlackList;
    };

    static QString suggestSyncFolder(NewFolderType folderType, const QUuid &accountUuid);

    /**
     * @brief Check a path for a new spaces sync root or spaces folder for validity.
     *
     * @param path The path to check
     * @param folderType The kind of folder that is to be created (Folder or Spaces sync root)
     * @param the account UUID for the which the folder is created
     * @return an error string if there is a problem, or an null string if the path is valid
     *
     * Checks:
     *  - spaces sync root not in a syncdb folder (a space folder)
     *  - spaces sync root not in another spaces sync root
     *  - space folder not in a syncdb folder (another space folder)
     *  - space folder *can* be in sync root, if:
     *  - space folder not in a spaces sync root of other account (check with account uuid) or (possibly branded) client
     */
    QString checkPathValidity(const QString &path, NewFolderType folderType, const QUuid &accountUuid) const;

    static std::unique_ptr<FolderMan> createInstance();

    ~FolderMan() override;

    /**
     * Helper to access the FolderMan instance
     * Warning: may be null in unit tests
     */
    // TODO: eliminate FolderMan as globally available resource.
    static FolderMan *instance();

    /**
     *  loads all folders from the config into the manager.
     *
     *  returns an error if a downgrade of a folder was detected or if the vfs plugin of a folder is missing, without touching the
     *  configuration. Otherwise it returns the number of folders that were set up (this can be zero when no folders were previously
     *  configured).
     *
     *  emits folderListChanged
     */
    Result<qsizetype, SetupFoldersError> setupFoldersFromConfig();

    /**
     *
     *  Extremely important refactoring todo: addFolder should not be public!
     *  It is currently "required" for some tests which is not really cool, as it does not represent a complete/standalone impl.
     *
     *  core step in any add folder routine. it validates the definition, instantiates vfs, instantiates the folder and validates whether
     *  it had setup errors.
     *
     *  it is up to the caller to create the local sync folder (corresponding to the local path in the def) using the new FolderManagementUtils::prepareFolder,
     *  connect the folder, save it to settings, etc.
     *
     */
    Folder *addFolder(AccountState *accountState, const FolderDefinition &folderDefinition);


    /**
     *  sets up sync folders/spaces after adding a new account via the gui
     */
    void setUpInitialSyncFolders(AccountState *accountState, bool useVfs);

    void setUpInitialSpaces(AccountState *accountState);


    // Refactoring todo: this function actually just returns the internal vector of folders. I do not see any evidence of
    // what is docced here, at least related to this specific function.
    // Propose changing the container to a hash or similar anyway to allow fast retrieval of folder by id and other
    // maintenance activities.
    /** Find folder setting keys that need to be ignored or deleted for being too new.
     *
     * The client has a maximum supported version for the folders lists (maxFoldersVersion
     * in folderman.cpp) and a second maximum version for the contained folder configuration
     * (FolderDefinition::maxSettingsVersion()). If a future client creates configurations
     * with higher versions the older client will not be able to process them.
     *
     * Skipping or deleting these keys prevents accidents when switching from a newer
     * client to an older one.
     *
     * This function scans through the settings and finds too-new entries that can be
     * ignored (ignoreKeys) and entries that have to be deleted to keep going (deleteKeys).
     *
     * This data is used in Application::configVersionMigration() to backward-migrate
     * future configurations (possibly with user confirmation for deletions) and in
     * FolderMan::setupFolders() to know which too-new folder configurations to skip.
     */
    QList<Folder *> folders() const;

    QList<Folder *> foldersForAccount(const QUuid &accountId);


    /**
     * Returns the folder which the file or directory stored in path is in
     *
     * Optionally, the path relative to the found folder is returned in
     * relativePath.
     */
    Folder *folderForPath(const QString &path, QString *relativePath = nullptr) const;

    /**
     * Ensures that a given directory does not contain a sync journal file.
     *
     * @returns false if the journal could not be removed, true otherwise.
     */
    static bool ensureJournalGone(const QString &journalDbFile);
    static bool ensureFilesystemSupported(const FolderDefinition &folderDefinition);

    SocketApi *socketApi();

    /**
     * Attempts to find a non-existing, acceptable path for creating a new sync folder.
     *
     * Uses \a basePath as the baseline. It'll return this path if it's acceptable.
     *
     * Note that this can fail. If someone syncs ~ and \a basePath is ~/ownCloud, no
     * subfolder of ~ would be a good candidate. When that happens \a basePath
     * is returned.
     */
    QString findGoodPathForNewSyncFolder(const QString &basePath, const QString &newFolder, NewFolderType folderType, const QUuid &accountUuid) const;

    bool ignoreHiddenFiles() const;
    void setIgnoreHiddenFiles(bool ignore);

    bool moveToTrash() const;
    /// This slot will tell all sync engines to reload the sync options.
    void updateMoveToTrash(bool trashIt);

    /** Shut down routine
     *
     *  first disable syncs
     *
     *  emits folderListChanged to empty set
     *
     *  Then save and remove all folders.
     *
     *  Includes routine to abort any running sync and waits for the abort to finish, for safety.
     *
     */
    void shutdown();

    /**
     * If enabled is set to false, no new folders will start to sync.
     * The current one will finish.
     */
    void setSyncEnabled(bool);

    SyncScheduler *scheduler() { return _scheduler; }

    void setDirtyProxy();

    [[nodiscard]] bool isSpaceSynced(GraphApi::Space *space) const;

    /**
     * adds a folder from a gui operation. this is a "presetup" step that converts the SycnConnectionDescription to a FolderDefinition
     * and does a few other things uniquely required by the gui workflow.
     *
     * this handler also saves the new folder def that is created by user request
     *
     * emits folderAdded(newFolder)
     */
    // todo: #1
    // todo: #2
    void addFolderFromGui(AccountState *accountState, const SyncConnectionDescription &config);

    // todo: #3
    void removeFolderSettings(Folder *folder);

    /**
     * @brief folder retrieves the folder given the spaceId, or null if no folder exists for the account and space combo
     */
    Folder *folder(const QUuid &accountId, const QString &spaceId) const;

Q_SIGNALS:
    /**
      * signal to indicate a folder has changed its sync state.
      *
      * Attention: The folder may be zero. Do a general update of the state then.
      */
    void folderSyncStateChange(Folder *);

    /**
     * Emitted whenever the list of folders changes substantially.
     * this includes after building the list for a new account or restore from config
     * also when removing folders in bulk, on account removed or shutdown.
     */
    void folderListChanged(const QUuid &accountId, const QList<Folder *> folders);
    // emitted on incremental folder additions (eg when the user uses the folder wizard to create a new sync)
    void folderAdded(const QUuid &accountId, Folder *folder);
    // emitted on incremental folder removal (eg when the user deletes a sync connection via gui)
    void folderRemoved(const QUuid &accountId, Folder *folder);

    // still working these out but generally this belongs in folderman more than anywhere else as it can cross ref
    // existing folders and track unsynced spaces
    // still need to figure out how to "track" synced folder count when a space had a folder but was deleted
    // server side. we show these as "unavailable" in the folder list but really not sure how the effectively dead folder
    // is "counted"
    // void syncedSpaceCountChanged(QUuid accountId, int syncedCount);
    // void unsyncedSpacesChanged(QUuid accountId, QSet<GraphApi::Space *> unsyncedSpaces, int totalSpaceCount);
    void unsyncedSpaceCountChanged(QUuid accountId, int unsyncedCount, int totalSpaces);

public Q_SLOTS:

    /**
     * Schedules folders of newly connected accounts, terminates and
     * de-schedules folders of disconnected accounts.
     */
    void slotIsConnectedChanged();

    /**
     * Triggers a sync run once the lock on the given file is removed.
     *
     * Automatically detemines the folder that's responsible for the file.
     * See slotWatchedFileUnlocked().
     */
    void slotSyncOnceFileUnlocks(const QString &path, FileSystem::LockMode mode);

    // emits folderRemoved
    void removeFolderFromGui(Folder *f);
    void forceFolderSync(Folder *f);

    // this was private which then required Application be a friend of FolderMan...
    // I am not sure why the Application seems to be the "master" minder of account manager signals
    // but I think this will soon change
    void slotServerVersionChanged(Account *account);

private Q_SLOTS:

    void slotFolderSyncPauseChanged(Folder *, bool paused);
    void slotFolderCanSyncChanged();
    void slotFolderSyncStarted();
    void slotFolderSyncFinished(const SyncResult &);

    void slotRemoveFoldersForAccount(AccountState *accountState);

    // saves folder using an internally created QSettings instance. This is used for "one off" persistence operations
    // that should be synced immediately - eg when the user adds a new folder sync from the gui or as slot to eg persist a property
    // change
    // see second version of saveFolder, below, for use when persisting many folders in a row
    void saveFolder(Folder *folder);


private:
    explicit FolderMan();

    /**
     * Adds a folder "from scratch" as oppossd to from config, which requires less setup than when you create the folder
     * from some dynamic operation (eg folders from new account or via the gui add folder sync operations).
     */
    Folder *addFolderFromScratch(AccountState *accountState, FolderDefinition &&definition, bool useVfs);

    /**
     *  private handler connected to spacesManager::ready signal
     *  this is a bit weird as you have to ask the manager if it's ready then wait for the signal before actually loading
     *  the spaces. this function loads all the spaces into folders in the FolderMan and saves them in an efficient manner
     *
     *  emits folderListChanged
     */
    void loadSpacesAndCreateFolders(AccountState *accountState, bool useVfs);

    /**
     *  similar to loadSpacesAndCreateFolders but it skips the folder creation and basically just calls onSpacesAdded to ensure the
     *  current spaces are known to the folderman when account is created using selective sync instead of sync all or use vfs
     */
    void loadSpacesAlone(AccountState *accountState);

    /**
     * @brief onSpacesAdded - handles notice from spaces manager that spaces were added
     * @param accountId - account the new spaces live in
     * @param spaces - the new spaces
     * @param totalSpaceCount - total space count after new spaces added
     *
     * important change: the spaces manager now filters out disabled spaces automatically so no one else should be trying to figure out
     * if a space is disabled or not - they will not be part of the active space set from now on
     */
    void onSpacesAdded(const QUuid &accountId, QList<GraphApi::Space *> spaces, int totalSpaceCount);

    /**
     * @brief onSpacesRemoved - handles notice from spaces manager that spaces were removed
     * @param accountId - account the spaces lived in
     * @param spaceIds - these are the spoace id's of removed spaces since the pointers are already gone
     * @param totalSpaceCount - the number of spaces available after removal
     *
     * important change: spaces that have been disabled will now appear in the "removed" collection because the spaces manager filters
     * them out from the start, now.
     */
    void onSpacesRemoved(const QUuid &accountId, QList<QString> spaceIds, int totalSpaceCount);

    /**
     *  reads the folder defs from the config for a single account.
     *  it is important to use a preconfigured settings instance here instead of using a series of one-off instances, to improve efficiecy
     *  by reducing file operations when loading many folders.
     *
     *  The settings should be configured to group "Accounts" before it's passed to this function.
     *
     *  returns false when a downgrade of the database is detected, true otherwise.
     */
    Result<void, SetupFoldersError> addFoldersFromConfigByAccount(QSettings &settings, AccountState *account);

    // tests folder def for minimum reqs
    bool validateFolderDefinition(const FolderDefinition &folderDefinition);

    /** Connects a folder instance, provided it has no setup errors
     */
    void connectFolder(Folder *folder);

    /* disconnects a folder instance, provided it has no setup errors
     */
    void disconnectFolder(Folder *folder);

    /* disconnects the signals that trigger autosave
     * this is a bit dirty imo but we need to disconnect the autosave handling when a folder is removed from the settings
     * because in the subsequent step where the folder is removed from the folder man, we will get a stray signal or two that causes it
     * to be written back to the config again.
     * we can't call removeFromSettings after removeFolderSync as the folder is deleted in that step
     * in future when we have a better encapsulation on the folder manager this small detail will be easier to manage.
     */
    void disconnectAutoSave(Folder *folder);

    /* saves folder using the given instance of config settings already set to group "Accounts"
     * The main purpose of this version is to allow using a single settings instance to persist multiple folders
     * in a row before syncing -> we save a lot of expensive file operations this way
     */
    void saveFolder(Folder *folder, QSettings &settings);

    // used to reduce file operation overhead when removing multiple folders
    // note: the settings need to be set to the group = accounts/accountIdAlias (alias provided by Account::groupIndex())
    void removeFolderSettings(const QByteArray &folderId, QSettings &settings);

    /**
     *  Removes a folder sync permanently and deletes the folder
     *  Not for general folder cleanup
     *  it is caller's responsibility to remove folder from settings if necessary.
     */
    void deleteFolderSync(Folder *);

    /** Queues all folders for syncing. */
    void scheduleAllFolders();

    // finds all folder configuration files
    // and create the folders
    QString getBackupName(QString fullPathName) const;

    // makes the folder known to the socket api
    // pair this with _socketApi->slotUnregisterPath(folder);
    void registerFolderWithSocketApi(Folder *folder);

    void scheduleFoldersForAccount(const QUuid &accountId);

    // Helper for `checkPathValidity`. It first checks if the folder `path` exists, and if not recusively checks its parent. When a folder
    // is found, it checks for sync root markers. See the documentation of `checkPathValidity` for when a path is valid. If the path
    // is valid, a null-string is returned. When a path is invalid, an error string is returned.
    //
    // For example: start with /x/y/z
    // First check is if z exists. If not, retry with /x/y.
    // Now if /x/y exists, check for markers wether this is used as a spaces folder, or a sync root for another account. If it is, return an error message. If
    // not, check /x. When a path is valid, the null string is returned.
    static QString findExistingFolderAndCheckValidity(const QString &path, NewFolderType folderType, const QUuid &accountUuid);

    QString _folderConfigPath;
    bool _ignoreHiddenFiles = true;
    bool _moveToTrash = false;

    /// Folder aliases from the settings that weren't read
    QSet<QString> _additionalBlockedFolderAliases;

    /// Watches files that couldn't be synced due to locks
    QScopedPointer<LockWatcher> _lockWatcher;

    /// Scheduled folders that should be synced as soon as possible
    SyncScheduler *_scheduler;

    std::unique_ptr<SocketApi> _socketApi;

    mutable QMap<QString, Result<void, QString>> _unsupportedConfigurationError;

    static FolderMan *_instance;

    // the inner hash contains the folder pointers hashed against their spaceId which makes any kind if retrieval *much*
    // faster. the folders need to be split by account id for a variety of reasons, but a very important factor is that the "shares" space
    // always has the same space id even across accounts.
    // uuid is the account id, qstring is the folder's space id, folder is obvious I hope
    QHash<QUuid, QHash<QString, Folder *>> _folders;


    // similar to the _folders container, unsynced spaces need to be split by account id primarily because the "shares" space
    // always has the same space id even across accounts.
    // inner hash contains the unsynced spaces hashed by spaceid
    // uuid is the account id, qstring is the space id, space is self explanatory
    QHash<QUuid, QHash<QString, GraphApi::Space *>> _unsyncedSpaces;

    // as far as I can tell these are paused folders, not to be confused with folders whose space is disabled. We add and remove folders to this
    // set when they are paused/resumed but aside from that we don't really do anything with it.
    QSet<Folder *> _disabledFolders;

    // the literal is needed to get the tests to build
    inline static const QString IgnoreHiddenFilesKey = QStringLiteral("ignoreHiddenFiles");
    inline static const QString MoveToTrashKey = QStringLiteral("moveToTrash");
};

} // namespace OCC
