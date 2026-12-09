# Contributing to SVT-AV2

SVT-AV2 is a work in progress, and the team continues to develop it.
Contributions are welcome: at this stage, a pull request or a precise bug
report helps the project more than criticism.

## License and contributor agreement

By contributing, you agree to release your contribution under the license and
patent terms of the project: the BSD 3-Clause Clear License and the Alliance
for Open Media Patent License 1.0 (see [LICENSE](LICENSE.md) and
[PATENTS](PATENTS.md)). You must first sign the AOMedia
[contributor agreement](https://aomedia.org/license/).

## Pull requests

- **A person reviews every pull request.** Keep each pull request small and
  easy to review: one fix or one feature, split into commits that can be read
  one at a time, each with a clear message. Very large pull requests or patches
  are closed without review.
- **At most 10 open pull requests.** To respect the reviewers' time and the CI
  resources, the project keeps at most 10 pull requests open. Pull requests
  opened beyond that are closed; open them again when the count is lower. The
  team works to review and merge the open ones quickly.
- **Follow the [code guidelines](Docs/CodingConventions.md#code-guidelines)
  and the [code style](STYLE.md).**
- **Test before you submit.** The change must build (see the
  [Build Guide](Docs/Build-Guide.md)), pass the unit tests
  (`-DBUILD_TESTING=ON`), and keep the encoder output decoding to the encoder
  reconstruction with libavm `v1.0.0` (see
  [Decode and verify](README.md#decode-and-verify)). If you change an option,
  update [Parameters](Docs/Parameters.md) and
  [test/param_check](test/param_check/README.md).
- **Commit with the email address of your contributor agreement**. This is so
  that the agreement check recognizes your commits. Alternative addresses are
  allowed, but strongly discouraged. If you wish to use an alternative email
  address, it should be communicated by email to @1480c1 using the email address
  on your contributor agreement.
- Maintainers merge with "rebase and merge", and use "squash and merge" only
  with the author's permission.

## Contributions made with AI agents

Contributions made with LLM agents and other AI tools are welcome. The AOMedia
policy on
[contributions in the context of AI tools](https://aomedia.org/about/legal/#contributions-in-the-context-of-ai-tools)
applies.

**Break your contribution into human-sized pull requests.** A person on the
team reviews every contribution before it is merged, so each pull request must
be small enough for a person to read and understand in one review. Agents make
large changes easy to produce; large pull requests are closed without review.

## Reporting bugs

Use the [issue tracker](https://github.com/AOMediaCodec/SVT-AV2/issues), and
search the existing issues first. Include the command line, the encoder version
(`svtav2 --version`), the platform and, if possible, a short input that shows
the problem.
