# Changelog

## [0.4.2](https://github.com/TzuH-Hsu/phm-edge-runtime/compare/v0.4.1...v0.4.2) (2026-12-25)


### Bug Fixes

* validate Makefile Python version up front ([#106](https://github.com/TzuH-Hsu/phm-edge-runtime/issues/106)) ([c9d1d7e](https://github.com/TzuH-Hsu/phm-edge-runtime/commit/c9d1d7ecf52c095a6a2e04a8038beb3bc3ae162b))

## [0.4.1](https://github.com/TzuH-Hsu/phm-edge-runtime/compare/v0.4.0...v0.4.1) (2026-12-16)


### Bug Fixes

* wait on busy SQLite locks in the disk queue ([#128](https://github.com/TzuH-Hsu/phm-edge-runtime/issues/128)) ([aed1d48](https://github.com/TzuH-Hsu/phm-edge-runtime/commit/aed1d4893f2140fae54ceb5565fb1cd6cef02f38))

## [0.4.0](https://github.com/TzuH-Hsu/phm-edge-runtime/compare/v0.3.1...v0.4.0) (2026-12-05)


### Features

* read disk queue status from one snapshot ([#110](https://github.com/TzuH-Hsu/phm-edge-runtime/issues/110)) ([846dc22](https://github.com/TzuH-Hsu/phm-edge-runtime/commit/846dc225e41c42678f4a0d86705e0b723c6677e3))


### Bug Fixes

* turn off the Dependabot policy auto-merge with the App token ([#124](https://github.com/TzuH-Hsu/phm-edge-runtime/issues/124)) ([54daa26](https://github.com/TzuH-Hsu/phm-edge-runtime/commit/54daa269544a571dd70829f21ae0ed1b18252da9))

## [0.3.1](https://github.com/TzuH-Hsu/phm-edge-runtime/compare/v0.3.0...v0.3.1) (2026-11-16)


### Bug Fixes

* pin clang-format and clang-tidy to LLVM 22 and satisfy its checks ([#103](https://github.com/TzuH-Hsu/phm-edge-runtime/issues/103)) ([30f977e](https://github.com/TzuH-Hsu/phm-edge-runtime/commit/30f977e9f03e21e95030bffc063a6fe02e1b98bf))

## [0.3.0](https://github.com/TzuH-Hsu/phm-edge-runtime/compare/v0.2.7...v0.3.0) (2026-11-02)


### Features

* add a disk-backed FIFO queue with a time-span bound and a drop record ([#93](https://github.com/TzuH-Hsu/phm-edge-runtime/issues/93)) ([a869d35](https://github.com/TzuH-Hsu/phm-edge-runtime/commit/a869d35650983b2e4914e9f09fd8bdf219819661))

## [0.2.7](https://github.com/TzuH-Hsu/phm-edge-runtime/compare/v0.2.6...v0.2.7) (2026-09-29)


### Bug Fixes

* take the template's v0.6.0 pr-lint and AGENTS.md changes ([#46](https://github.com/TzuH-Hsu/phm-edge-runtime/issues/46)) ([f5bcb40](https://github.com/TzuH-Hsu/phm-edge-runtime/commit/f5bcb40d664ef598a93ce85fe5186eab3f56aeaf))

## [0.2.6](https://github.com/TzuH-Hsu/phm-edge-runtime/compare/v0.2.5...v0.2.6) (2026-09-28)


### Bug Fixes

* take the template's v0.5.7 pr-lint fixes and SPDX headers ([#43](https://github.com/TzuH-Hsu/phm-edge-runtime/issues/43)) ([0de1afe](https://github.com/TzuH-Hsu/phm-edge-runtime/commit/0de1afefc8fcb1e52184c8ce2f11c6c054e0a4ce))

## [0.2.5](https://github.com/TzuH-Hsu/phm-edge-runtime/compare/v0.2.4...v0.2.5) (2026-09-26)


### Bug Fixes

* switch off syft's Actions catalogers instead of excluding .github ([#32](https://github.com/TzuH-Hsu/phm-edge-runtime/issues/32)) ([82cb863](https://github.com/TzuH-Hsu/phm-edge-runtime/commit/82cb8633d30e7cb0f626ee582995b49de6a65dfe))

## [0.2.4](https://github.com/TzuH-Hsu/phm-edge-runtime/compare/v0.2.3...v0.2.4) (2026-09-25)


### Bug Fixes

* exclude GitHub Actions from the licence check and SBOM ([#29](https://github.com/TzuH-Hsu/phm-edge-runtime/issues/29)) ([2ca3829](https://github.com/TzuH-Hsu/phm-edge-runtime/commit/2ca3829e23c0b738b4b2eaa1d90a07e6db2a45b2))

## [0.2.3](https://github.com/TzuH-Hsu/phm-edge-runtime/compare/v0.2.2...v0.2.3) (2026-09-25)


### Bug Fixes

* check nested submodules and accept permissive BSD variants ([#26](https://github.com/TzuH-Hsu/phm-edge-runtime/issues/26)) ([5616475](https://github.com/TzuH-Hsu/phm-edge-runtime/commit/561647551fc5a5ad7f8ef4ed7039e93ad885480b))

## [0.2.2](https://github.com/TzuH-Hsu/phm-edge-runtime/compare/v0.2.1...v0.2.2) (2026-09-25)


### Bug Fixes

* enforce the licence allowlist instead of a copyleft denylist ([#23](https://github.com/TzuH-Hsu/phm-edge-runtime/issues/23)) ([78561ac](https://github.com/TzuH-Hsu/phm-edge-runtime/commit/78561ac013c7e060f5201db03b9048bcd0809e52))

## [0.2.1](https://github.com/TzuH-Hsu/phm-edge-runtime/compare/v0.2.0...v0.2.1) (2026-09-25)


### Bug Fixes

* take the template's v0.5.5 labeler and check scripts ([#20](https://github.com/TzuH-Hsu/phm-edge-runtime/issues/20)) ([d7caae1](https://github.com/TzuH-Hsu/phm-edge-runtime/commit/d7caae12bcfc01f96efd10b5226b0e7b1f398084))

## [0.2.0](https://github.com/TzuH-Hsu/phm-edge-runtime/compare/v0.1.1...v0.2.0) (2026-09-21)


### Features

* adopt the template's CI self-checks (labeler v2, form check, PR lint) ([#15](https://github.com/TzuH-Hsu/phm-edge-runtime/issues/15)) ([e11c364](https://github.com/TzuH-Hsu/phm-edge-runtime/commit/e11c3643d68a7e1f19a3edba6a8beed6e5e31333))

## [0.1.1](https://github.com/TzuH-Hsu/phm-edge-runtime/compare/v0.1.0...v0.1.1) (2026-09-15)


### Bug Fixes

* align the area allowlist and issue-form options with labels.yml ([#10](https://github.com/TzuH-Hsu/phm-edge-runtime/issues/10)) ([f0252e7](https://github.com/TzuH-Hsu/phm-edge-runtime/commit/f0252e7c2c6218a140f34f6181904011b52b530b))
* stop the issue labeler stripping hand-added type:* labels ([#7](https://github.com/TzuH-Hsu/phm-edge-runtime/issues/7)) ([d070b75](https://github.com/TzuH-Hsu/phm-edge-runtime/commit/d070b753d280fe6216cd9f5c3875d44745a3bf95))

## 0.1.0 (2026-09-07)


### Features

* retire the agent-ok and by-agent label mechanism ([#3](https://github.com/TzuH-Hsu/phm-edge-runtime/issues/3)) ([a248f07](https://github.com/TzuH-Hsu/phm-edge-runtime/commit/a248f07185d64b7cb0d72d145ce2f9234cb4e559))
