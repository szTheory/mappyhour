# Maintainer workflow

After cloning, run `git config core.hooksPath .githooks` once. Run
`tools/check.sh` locally. GitHub Actions runs the same gate from a full
source checkout. Add the implementation's checks to this entry point when
they become available.

Pull requests are gated on Linux only, through the `ci-gate` job, which includes
the package build and its RetroArch check unless only documents changed. macOS and
Windows run weekly when `main` has changed, on manual dispatch of the Platforms
workflow (use it for platform-specific changes), and before a release. The
Release workflow takes an existing tag and leaves a draft only when Linux,
macOS, Windows and the RetroArch package check all pass. Publish only such a
draft; a release made by hand skips these gates. Publishing the draft is
a separate decision.
The runner has no private files, so before publishing, download the draft's
archive and check it on a machine that has them.

The hooks and CI reject reserved private paths in the source index and
reachable history. Hooks can be bypassed. Require the Actions job when
configuring branch protection. Review staged content and package contents as
well, since a path check cannot recognize private material copied to an
ordinary source file or log. Use explicit package inputs.

Keep machine-specific assets in ignored local directories or external storage.
The source-only clone contains everything needed to run the source gate.
