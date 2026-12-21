# The protection drift token

The scheduled protection drift check (`protection-drift.yml`) and the release
preflight both call `tools/check-protection.py --check`. That command reads the
live rulesets and repository settings, which needs repository administration
read. The Actions `GITHUB_TOKEN` cannot hold that permission, so the check
authenticates with a fine-grained personal access token stored as the
`PROTECTION_TOKEN` repository secret.

Everything except creating the token is automated. The token is the one step a
maintainer must do in their own account, because GitHub only issues it to an
authenticated person.

## What the token is allowed to do

| Setting | Value |
|---------|-------|
| Resource owner | the account that owns the repository |
| Repository access | only `mappyhour` |
| Administration | Read-only (rulesets and the immutable-releases flag) |
| Contents | Read and write (the merge settings; see below) |
| Metadata | Read-only (mandatory for every fine-grained token) |
| Expiration | 90 days is a reasonable default |

Nothing else. The check only reads rulesets, repository settings and the
immutable-releases flag; it never writes.

### Why Contents write

GitHub's "Get a repository" endpoint notes that merge-related settings
(`allow_merge_commit`, `allow_squash_merge`, `allow_rebase_merge`,
`delete_branch_on_merge`, `allow_update_branch`, `allow_auto_merge`) are
visible only to a token with `contents:read` and `contents:write`. A token with
Administration read alone sees `default_branch` but not those fields, so the
check reports `ERROR reason=settings-unverified` rather than a false pass.

The grant is wider than the check needs, so keep it bounded: the token is
scoped to this one repository, it lives only in the `PROTECTION_TOKEN` secret,
and the committed JSON is read from the default branch only. The drift workflow
runs only when `github.ref_name` is the default branch, and the release
preflight checks out `github.event.repository.default_branch`, so a branch's
weaker JSON cannot drive either check. The workflow's own `GITHUB_TOKEN` stays
read-only.

### The bypass-actor blind spot

When the token cannot read a ruleset's `bypass_actors`, GitHub omits the field.
The check then accepts the ruleset only when `current_user_can_bypass` is
`never`, but that field describes the requesting user, not whether the ruleset
has any bypass actors. A read-only token therefore cannot prove the committed
`bypass_actors: []` still holds: a ruleset that gained a bypass actor the token
is not in would still report `never` and pass. `ERROR reason=bypass-unverified`
appears only when `current_user_can_bypass` is not `never`.

The authoritative bypass check is the local `python3 -I
tools/check-protection.py --check` run as the repository owner, or a credential
that can read `bypass_actors`. Treat a weekly PASS with the read-only token as
covering the other ruleset fields, not bypass actors.

## Create it

1. Open <https://github.com/settings/personal-access-tokens/new>.
2. Name it `mappyhour protection drift` and set an expiration.
3. Under **Repository access**, choose **Only select repositories** and pick
   `mappyhour`.
4. Under **Permissions → Repository permissions**, set
   **Administration** to **Read-only** and **Contents** to **Read and write**.
   Leave **Metadata** at **Read-only**. Administration read alone is not enough:
   the merge settings need Contents write.
5. Generate the token and copy it. GitHub shows it once.

## Store it

Either path works; the command is the faster one.

```
gh secret set PROTECTION_TOKEN --repo szTheory/mappyhour
```

Paste the token when prompted. In the browser: **Settings → Secrets and
variables → Actions → New repository secret**, name `PROTECTION_TOKEN`, paste
the value.

## Prove it

Dispatch the drift workflow once and read its single line:

```
gh workflow run protection-drift.yml --repo szTheory/mappyhour --ref main
gh run watch --repo szTheory/mappyhour
```

A working token prints:

```
protection-check: PASS rulesets=2 settings=7 immutable=enabled legacy=absent
```

The scheduled drift job prints `protection-drift: SKIPPED reason=no-token` and
passes when the secret is absent; a fork or a checkout without the secret is
never blocked there. The release preflight is stricter: on `szTheory/mappyhour`
a missing secret fails the job with `protection-drift: FAIL reason=no-token`,
so a release cannot be cut without the drift check. A fork still skips it.

## When it fails

| Line | Meaning | Fix |
|------|---------|-----|
| `protection-drift: SKIPPED reason=no-token` | the secret is absent on the scheduled or a fork run | store it as above |
| `protection-drift: FAIL reason=no-token` | the secret is absent on a release preflight for this repository | store it as above |
| `protection-check: ERROR reason=settings-unverified` | the token cannot read the merge settings (they are omitted from the response) | grant **Contents: Read and write**; Administration read alone does not expose them |
| `protection-check: ERROR reason=bypass-unverified` | the token cannot read `bypass_actors` and `current_user_can_bypass` is not `never` | run the local owner check; the read-only token cannot verify bypass actors |
| `protection-check: ERROR reason=gh` or `reason=api` | the token is expired, revoked or scoped to another repository | issue a new token and replace the secret |
| `protection-check: FAIL reason=drift field=…` | the live repository really drifted | run `python3 -I tools/check-protection.py --apply` from a clean checkout, then re-check |

The drift job fails loudly on an invalid token rather than skipping, so an
expired token is visible on the next weekly run instead of silently disabling
the check.

## Rotation

The token expires. When it does, the weekly run fails with `ERROR reason=gh`.
Create a replacement, set the secret again, and re-dispatch the workflow. The
committed rulesets and settings are the source of truth; nothing else changes.

## Where the check runs

- `protection-drift.yml` — weekly and on dispatch, the scheduled proof.
- `release.yml` — before a draft is created, so a release cannot be cut on a
  drifted repository.
- Locally — `python3 -I tools/check-protection.py --check` with the owner's
  `gh` login; `--apply` writes the committed state to the live repository.
