/*
 * Copyright (C) by Daniel Molkentin <danimo@owncloud.com>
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

#include "gui/networkinformation.h"
#include "gui/owncloudguilib.h"

#include "connectionvalidator.h"
#include "fetchserversettings.h"
#include "libsync/network/jobqueue.h"

#include "account.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QPointer>
#include <QTimer>
#include <QtQmlIntegration/QtQmlIntegration>
#include <memory>


class QDialog;
class QMessageBox;
class QSettings;

namespace OCC {

class QuotaInfo;
class TlsErrorDialog;

/**
 * @brief Extra info about an ownCloud server account.
 * @ingroup gui
 */
class OWNCLOUDGUI_EXPORT AccountState : public QObject
{
    Q_OBJECT
    Q_PROPERTY(Account *account READ accountForQml CONSTANT)
    Q_PROPERTY(bool isConnected READ isConnected NOTIFY isConnectedChanged)
    Q_PROPERTY(AccountState::State state READ state NOTIFY stateChanged)
    QML_ELEMENT
    QML_UNCREATABLE("Only created by AccountManager")

public:
    enum State {
        /// Not even attempting to connect, most likely because the
        /// user explicitly signed out or cancelled a credential dialog.
        SignedOut,

        /// Account would like to be connected but hasn't heard back yet.
        Disconnected,

        /// The account is successfully talking to the server.
        Connected,

        /// There's a temporary problem with talking to the server,
        /// don't bother the user too much and try again.
        ServiceUnavailable,

        /// Similar to ServiceUnavailable, but we know the server is down
        /// for maintenance
        MaintenanceMode,

        /// Could not communicate with the server for some reason.
        /// We assume this may resolve itself over time and will try
        /// again automatically.
        NetworkError,

        /// Server configuration error. (For example: unsupported version)
        ConfigurationError,

        /// We are currently asking the user for credentials
        AskingCredentials,

        Connecting
    };
    Q_ENUM(State)

    /// The actual current connectivity status.
    typedef ConnectionValidator::Status ConnectionStatus;

    /// Use the account as parent
    explicit AccountState(Account *account);
    ~AccountState() override;

    /** Creates an account state from settings and an Account object.
     *
     * Use from AccountManager with a prepared QSettings object only.
     */
    static AccountState *loadFromSettings(Account *account, const QSettings &settings);

    /** Writes account state information to settings.
     *
     * It does not write the Account data.
     */
    void writeToSettings(QSettings &settings) const;

    Account *account() const;

    ConnectionStatus connectionStatus() const;
    QStringList connectionErrors() const;

    State state() const;

    bool isSignedOut() const;

    [[nodiscard]] bool readyForSync() const;

    /** A user-triggered sign out which disconnects, stops syncs
     * for the account and forgets the password. */
    void signOutByUi();

    /** Tries to connect from scratch.
     *
     * Does nothing for signed out accounts.
     * Connected accounts will be disconnected and try anew.
     * Disconnected accounts will go to checkConnectivity().
     *
     * Useful for when network settings (proxy) change.
     */
    void freshConnectionAttempt();

    /// Move from SignedOut state to Disconnected (attempting to connect)
    void signIn();

    bool isConnected() const;

    /** Returns a new settings object for this account, already in the right groups. */
    std::unique_ptr<QSettings> settings();

    /** Mark the timestamp when the last successful ETag check happened for
     *  this account.
     *  The checkConnectivity() method uses the timestamp to save a call to
     *  the server to validate the connection if the last successful etag job
     *  was not so long ago.
     */
    void tagLastSuccessfulETagRequest(const QDateTime &tp);

    /***
     * The account is set up for the first time, this may take some time
     */
    bool isSettingUp() const;
    void setSettingUp(bool settingUp);

    /// Triggers a ping to the server to update state, connection status and errors.
    /// blockJobs determines if we block the job queue while the connection is checked
    void checkConnectivity(bool blockJobs = false);
    void fetchServerSettings();

private:
    void setState(State state);

Q_SIGNALS:
    void stateChanged(State state);
    void isConnectedChanged();
    void isSettingUpChanged(bool settingUp);

protected Q_SLOTS:
    void slotConnectionValidatorResult(ConnectionValidator::Status status, const QStringList &errors);
    void slotFetchServerSettingsResult(OCC::FetchServerSettingsRunner::Result result);
    void slotInvalidCredentials();
    void slotCredentialsFetched();

private:
    Account *accountForQml() const;
    QPointer<Account> _account;
    JobQueueGuard _queueGuard;
    State _state;
    ConnectionStatus _connectionStatus;
    QStringList _connectionErrors;
    bool _waitingForNewCredentials;

    bool _settingUp = false;

    QDateTime _timeOfLastETagCheck;

    inline static const std::chrono::seconds DefaultPollInterval{30};

    // the effective poll interval is potentially updated in slotFetchServerSettingsResult and should not be changed elsewhere
    // unless/until we add a legit local setting to influence this, the poll interval comes from the capabilites OR it is the default
    // of 30 seconds
    std::chrono::seconds _effectivePollInterval = DefaultPollInterval;

    ConnectionValidator *_connectionValidator;
    void resetConnectionValidator();
    void resetFetchServerSettingsRunner();

    void connectAccount();
    void connectNetworkInformation();

    void onNetworkReachabilityChanged(NetworkInformation::Reachability reachability);
    void onNetworkMeteredChanged(bool isMetered);
    void onBehindCaptivePortalChanged(bool isCaptive);

    // this doesn't completely thrill me because it has dependencies on the rest of the gui but for now, it's
    // ok and making it private is pretty sweet, too.
    void confirmUrlUpdate(const QUrl &newUrl);

    // handles ssl errors from the ConnectionValidator
    // if there are ssl errors it will pop a dialog asking user to accept new certificate.
    // if that is accepted, we update the certificate on the account, then rerun checkConnection using jobsWereBlocked,
    // which is what was in play during the connection check that produced the error(s)
    void handleSslConnectionErrors(const QList<QSslError> &errors, bool jobsWereBlocked);

    /**
     * Starts counting when the server starts being back up after 503 or
     * maintenance mode. The account will only become connected once this
     * timer exceeds the _maintenanceToConnectedDelay value.
     */
    QElapsedTimer _timeSinceMaintenanceOver;

    /**
     * Milliseconds for which to delay reconnection after 503/maintenance.
     */
    std::chrono::milliseconds _maintenanceToConnectedDelay;

    QuotaInfo *_quotaInfo = nullptr;

    QPointer<FetchServerSettingsRunner> _fetchServerSettingsRunner;

    // this flag is used to trigger fetchServerSettings after the next successful reconnect
    // reasons the flag is set to true:
    //      we just started the app
    //      account was just created
    //      user re-authenticated (by choice or by server demand)
    //      last attempt to fetch the settings was somehow interrupted - since the attempt was underway, re-run it next opportunity
    bool _needsServerSettingsRefresh = false;

    // interval to run fetchServerSettings on a timer: default to 60 minutes
    int _fetchServerSettingsInterval = 3600000;

    // the only poll timer. Restarted whenever a fetch starts, so the polling also survives failed fetches
    QTimer _fetchServerSettingsTimer;
};
}

Q_DECLARE_METATYPE(OCC::AccountState *)
