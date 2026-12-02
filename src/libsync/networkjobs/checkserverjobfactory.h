/*
 * Copyright (C) Fabian Müller <fmueller@owncloud.com>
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

#include "abstractcorejob.h"

#include <QJsonObject>

#include <chrono>
#include <optional>

namespace OCC {

class OWNCLOUDSYNC_EXPORT CheckServerJobResult
{

public:
    CheckServerJobResult();
    CheckServerJobResult(const QJsonObject &statusObject, const QUrl &serverUrl);

    QJsonObject statusObject() const;
    QUrl serverUrl() const;

private:
    const QJsonObject _statusObject;
    const QUrl _serverUrl;
};


class OWNCLOUDSYNC_EXPORT CheckServerJobFactory : public AbstractCoreJobFactory
{
public:
    using AbstractCoreJobFactory::AbstractCoreJobFactory;

    /**
     * clearCookies: Whether to clear the cookies before we start the CheckServerJob job
     */
    static CheckServerJobFactory createFromAccount(const Account *account, bool clearCookies);

    // the parent arg should be a fallback - we should be deleting jobs explicitly as soon as they are finished
    // also note we create a "one off" nam for each checkServerJob so that is parented by the job for ensured cleanup
    CoreJob *startJob(const QUrl &url, QObject *parent) override;

    /**
     * Override the transfer timeout of the status.php request, defaults to AbstractNetworkJob::httpTimeout
     */
    void setTimeout(std::chrono::milliseconds timeout);

private:
    std::optional<std::chrono::milliseconds> _timeout;
};

} // OCC

Q_DECLARE_METATYPE(OCC::CheckServerJobResult)
