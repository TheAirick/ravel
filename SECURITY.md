# Security

Ravel is a very early preview. It is made by one person with AI helpers.
Please keep another browser for banking, work and anything else that matters.
Security fixes go into the latest release or nightly only. Please update older previews.

## Report a security problem privately

Please keep unpatched problems out of public issues, pull requests and social media.

1. Open the [Security tab](https://github.com/TheAirick/ravel/security).
2. Click [Report a vulnerability](https://github.com/TheAirick/ravel/security/advisories/new).
3. Describe what happened, who could be affected, and how to reproduce it with test data.
   Include your Ravel version (**Settings → About**), Linux distribution and desktop.
   Tell us if the issue is public or anyone is exploiting it.

If you cannot use GitHub, email **security@ravelbrowser.com**. Ask for a PGP key
and verify the fingerprint through an independent channel before sending sensitive
details. Leave out passwords, session cookies and real browsing data.

## What to expect

We aim to acknowledge reports within **72 hours** and share our assessment and
next steps within **7 days**. Please allow **90 days** from the first report for
coordinated disclosure. We aim to fix serious problems sooner and agree on a
publication date with you. We will credit you only with your permission.

## In scope

We welcome reports about misleading addresses or permission prompts, isolation
between tabs and Spaces, downloads, imports, autofill and stored credentials.
This includes local automation, access to private networks or files, command
execution through settings, the sandbox, packaging and release integrity.

Ravel shows web pages with the [Ladybird](https://ladybird.org) engine. If you
can't tell whether a problem is in Ravel or in Ladybird, report it here.
We will help coordinate private disclosure and an engine update with Ladybird.

## Out of scope

Ordinary resource exhaustion from opening many tabs, attacks that require
unsafe developer flags, and control an attacker already has as root or as your
local user are outside this policy. Please report any new privilege, sandbox
escape or bypass of a documented security boundary.

## Safe Harbor

We will not pursue legal action for good-faith research on Ravel that follows
this policy. Test only with permission, avoid harm and disruption, respect
other people's privacy and give us time to fix the problem before publication.
This commitment applies to Ravel and cannot bind third parties.
