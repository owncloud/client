Bugfix: Fix crashes in the account and main window

The client could crash when updating the folder actions of an account while no
folder was selected or the selected folder had just been removed, and when a
dialog in the main window was closed after the account it belonged to had been
removed.

https://github.com/owncloud/client/pull/XXXXX
