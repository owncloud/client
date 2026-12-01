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

#include "owncloudlib.h"

#include <QNetworkProxy>
#include <QSettings>
#include <QSharedPointer>
#include <QString>
#include <QVariant>

#include <memory>
#include <optional>

class QWidget;
class QHeaderView;
class ExcludedFiles;

namespace OCC {

class AbstractCredentials;

/**
 * @brief The ConfigFile class
 * @ingroup libsync
 */
class OWNCLOUDSYNC_EXPORT ConfigFile
{
public:
    static QString configPath();
    static QString configFile();
    static QSettings makeQSettings();
    static bool exists();

    ConfigFile();

    /**
     * Creates a backup of the file
     *
     * Returns the path of the new backup.
     */
    QString backup() const;

    /// Used for testing, so we do not change the user's config file.
    // this is *only* used for testing. Try to do something here as generally we should not allow changing the config location
    // by any rando via a public interface.
    static bool setConfDir(const QString &value);

    /**  Returns a new settings pre-set in a specific group. */
    // todo: having a pointer for this is questionable - it could just be an instance which will go out of scope in the caller,
    // which is more "normal" for QSettings.
    // having this at all is questionable too. Generally, the callers hold/define the group name they want to use, so it's more
    // reasonable to have them get the settings then set the group as needed in their save/restore routine. It's already convenient
    // enough in scope of settings, so imo having a convenience function is overkill.
    // It's still in use in several areas so I will leave it alone for now, but future should get rid of this
    // in favor of local group specification
    static std::unique_ptr<QSettings> settingsWithGroup(const QString &group);

    /** The client version that last used this settings file.
        Updated by configVersionMigration() at client startup. */
    QString clientVersionWithBuildNumberString() const;
    void setClientVersionWithBuildNumberString(const QString &version);

    // the following are config values that are hosted in the general settings and its associated editors
    // these should eventually be moved to the settings impl but for now it's fairly ok to leave them here.
    // todo #63 - these persistence routines should be moved to General Settings impl and handled by a real controller, not this config
    // and not the gui
    // ---------------------------
    bool monoIcons() const;
    void setMonoIcons(bool);

    // gui elemement: "show desktop notifications" checkbox
    bool optionalDesktopNotifications() const;
    void setOptionalDesktopNotifications(bool show);

    // dropdown language selector
    QString uiLanguage() const;
    void setUiLanguage(const QString &uiLanguage);

    bool crashReporterEnabled() const;
    void setCrashReporterEnabled(bool enabled);

    /** Whether to set up logging to a temp directory on startup.
     *
     * Configured via the log window. Not used if command line sets up logging.
     */
    bool loggingEnabled() const;
    void setLoggingEnabled(bool enabled);

    /** Number of log files to keep */
    int maxLogsToKeep() const;
    void setMaxLogsToKeep(int number);

    /** Whether to log http traffic */
    bool HttpLoggingEnabled() const;

    /**
     * Set up HTTP logging.
     * This method should be called during application startup to make sure no messages are missed.
     */
    void configureHttpLogging(std::optional<bool> enable = std::nullopt);

    // proxy settings from the network area of gui
    void setProxyType(
        QNetworkProxy::ProxyType proxyType, const QString &host = QString(), int port = 0, bool needsAuth = false, const QString &user = QString());
    int proxyType() const;
    QString proxyHostName() const;
    int proxyPort() const;
    bool proxyNeedsAuth() const;
    QString proxyUser() const;

    // metered connections are only available on windows and some linux configs. In case metered connections are not supported
    // the associated checkbox is hidden in the gui/setting is not in play
    bool pauseSyncWhenMetered() const;
    void setPauseSyncWhenMetered(bool isChecked);
    // -------------------------------------
    // end general settings related values

    // these are related to the checked elements in the sync errors gui. todo DC-343: move this handling to the errors gui impl
    std::optional<QStringList> issuesWidgetFilter() const;
    void setIssuesWidgetFilter(const QStringList &checked);

    // todo: best moved to main window controller
    void saveGeometry(QWidget *w);
    void restoreGeometry(QWidget *w);

    // todo: best moved to the header impl (or related controller once we have one)
    void saveGeometryHeader(QHeaderView *header);
    bool restoreGeometryHeader(QHeaderView *header);

    // file exclude impls. as far as I can see these are only supporting the setupDefaultExcludedFiles routine but
    // needs more investigation.
    // in general though, this logic belongs elsewhere - most likely in the ExcludedFiles impl as look - setupDefaultExcludeFilePaths
    // is updating the ExludedFiles instance.
    // I just...sigh
    enum ExcludedFileScope { UserScope, SystemScope };

    QString excludeFile(ExcludedFileScope scope) const;
    static QString excludeFileFromSystem(); // doesn't access config dir
    /// Add the system and user exclude file path to the ExcludedFiles instance.
    // todo: move this - no setter so does not particularly belong in settings.
    static void setupDefaultExcludeFilePaths(ExcludedFiles &excludedFiles);

private:
    QVariant getValue(const QString &param, const QString &group = QString(),
        const QVariant &defaultValue = QVariant()) const;

private:
    static QString _confDir;
};
}
