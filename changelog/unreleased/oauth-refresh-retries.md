Bugfix: Prevent overlapping OAuth token refreshes and unexpected sign-outs

The client sometimes retried a refresh after sign-out or let an old response
overwrite credentials from a newer sign-in. We fixed these races and prevented
retries with an empty refresh token. We also added up to three retries at
30-second intervals for OAuth `invalid_request` responses before asking the
user to sign in again.

https://www.rfc-editor.org/rfc/rfc6749#section-5.2
