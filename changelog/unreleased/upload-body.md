Bugfix: Crash when an upload is cancelled

The client could crash when an upload was cancelled while it was still sending
data, for example when a sync was aborted. The data being uploaded was freed
while Qt was still reading it.

https://github.com/owncloud/client/pull/XXXXX
