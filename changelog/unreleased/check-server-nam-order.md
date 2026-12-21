Bugfix: Delete a pending connection check before its network manager

When the client cancelled a connection check while the server had not answered
yet, for example on a new connectivity check or when the server reported
maintenance, it deleted the network manager before the request that manager had
sent. The request is now deleted first.

https://github.com/owncloud/client/pull/XXXXX
