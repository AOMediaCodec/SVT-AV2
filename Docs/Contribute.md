[Top level](../README.md)

# How to Contribute to SVT-AV2

We welcome contributions to SVT-AV2. By contributing to the project, you agree
to the license, patent and copyright terms of the AOMedia license and patent
license, and to the release of your contribution under these terms. See
[LICENSE](../LICENSE.md) and [PATENTS](../PATENTS.md).

## Contributor agreement

You must sign the appropriate
[contributor agreement](https://aomedia.org/license/) so that AOMedia has the
right to distribute your changes.

## Contribution process

- Follow the [contributing guidelines](../CONTRIBUTING.md), the
  [code style](../STYLE.md) and the [coding conventions](CodingConventions.md).
- Check that your change builds; see the [Build Guide](Build-Guide.md).
- Run the unit tests (`-DBUILD_TESTING=ON`) and check that the encoder output
  still decodes with the AV2 reference decoder, as described in the
  [user guide](svt-av2_encoder_user_guide.md#decoding-and-verifying).
- If you change an option, keep [Parameters](Parameters.md) and
  [test/param_check](../test/param_check/README.md) in sync with the code.
- Submit a pull request on GitHub for review.

## Reporting bugs

Use the [issue tracker](https://github.com/AOMediaCodec/SVT-AV2/issues). Search
the existing issues before opening a new one. Include the command line, the
encoder version (`SvtAv2EncApp --version`), the platform, and, if possible, a
short input that shows the problem.
