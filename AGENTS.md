# Automated-agent instructions

These instructions supplement the human-facing policy and apply to the entire
repository. Follow the stricter requirement when instructions overlap.

1. Read [`CONTRIBUTING.md`](CONTRIBUTING.md) and the complete
   [downstream policy](docs/downstream/maintenance-policy.md) before changing
   the repository.
2. Follow the issue qualification, commit-message, changed-path, review, and
   merge contracts in the
   [contribution workflow](docs/downstream/contribution-workflow.md).
3. Preserve the source, release, retirement, and rollback contracts linked from
   [`DOWNSTREAM_MAINTENANCE.md`](DOWNSTREAM_MAINTENANCE.md).
4. Use `Agent-Authored: OpenAI Codex` when Codex substantively writes a commit;
   use the applicable disclosure form documented in the contribution workflow
   for other participation.
5. Never invent a human co-author identity for an automated agent. Repeat the
   agent disclosure in the pull-request description.
6. Do not commit credentials, device secrets, private network details, raw
   captures, generated logs, profiler output, build trees, or local IDE and
   environment files.
7. Match verification to risk. Wire behavior, callback lifetime, memory safety,
   concurrency, ABI, and physical-device claims require corresponding focused
   evidence.
8. Treat this repository as a maintained downstream, preserve upstream license
   notices and attribution, and do not claim new protocol authority.
9. Ground commit-contract review findings in the exact Git commit message and
   SHA, following the [commit-review evidence requirements](docs/downstream/contribution-workflow.md#commit-review-evidence).
   A pull-request title, description, or review summary is not a commit message.
   Report validation commands and exit results only when actually observed;
   unavailable commit evidence is a review limitation, not a contract failure.

## Consumer project handoff

For authorized Scann3r work, keep the qualified issue and its PR here.
Check both original URLs in [Project 3](https://github.com/users/pOmelchenko/projects/3)
before adding missing cards. Verify Status, Priority and one Subproject by
outcome on each. SDK contracts usually belong to Platform and contribution
tooling to Infrastructure. Preserve manual fields. Report any access gaps
without changing credentials. Standalone contributions follow the local
intake and review contract without requiring a consumer checkout.

Keep independent integration and physical acceptance with the consumer.
Link a required result across repositories when authorized. Never expose
private consumer evidence. An SDK merge does not update a consumer pin or
qualify that deployment. Use `Refs #N` while SDK acceptance remains open and
check the issue separately after merge. Preserve the draft, current-head
review and commit requirements above.
