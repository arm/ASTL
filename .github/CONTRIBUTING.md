<!--
SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>

SPDX-License-Identifier: Apache-2.0
-->

# Contribution Guide

Thank you for your interest in contributing to our project! We strive to maintain a welcoming and inclusive community.

## Ways to Contribute

There are multiple ways you can contribute to this project:

1. **Report an Issue or make a feature request**
   If you encounter a bug, have a suggestion or would like to make a feature request,
   please open an ticket on our
   [Jira project](https://jira.arm.com/browse/ASCT)
   to report bug or make a feature request.

2. **Open a Pull Request**: Contributions are welcome, whether you're fixing a bug, adding a new feature, or improving
   documentation. You can submit a pull request to our
   [GitHub repository](https://github.com/Arm-Debug/ASTL/pulls) to:
   - Provide a bug fix
   - Add new features or enhancements
   - Improve or expand existing documentation

### Report an Issue or Make a Feature Request

Please feel free to open a ticket on our [Jira project](https://jira.arm.com/browse/ASCT)
to report misbehavior (i.e. bugs)

Issues are your best way to interact directly with the maintenance team and the community.
We encourage you to append implementation suggestions as this helps to decrease the
workload of the very limited maintenance team.

We shall be monitoring and responding to issues as best we can.
Please attempt to avoid filing duplicates of open or closed items when possible.

### Open a Pull Request

Check the [open pull requests](https://github.com/Arm-Debug/ASTL/pulls) when you plan a change and again before
you submit it. Look for PRs that address the same feature or part of it. If you find overlap, coordinate with the
author and reuse or build on the work under review to avoid implementing it twice.

For a large change, open a design review PR before you start implementation. For example, a design for workload-aware
metrics could go in `doc/design/workload/README.md`. Use the PR to discuss how the feature should work. Link the
design PR to a Jira ticket in most cases. The ticket should state the requirements, the scope, and how the change
will affect users. Write the design in short sentences and use consistent terms. Aim for roughly 80% adherence to
ASD-STE100 (Simplified Technical English) so readers from different backgrounds can follow it.

Keep each PR focused on one change that a reviewer can understand on its own. Use 2,500 changed lines (additions
plus deletions) as a flexible threshold. When a change is large, look for ways to split it into a stack of GitHub PRs.
For example, put a shared interface in the first PR and base the PR that uses it on that branch. Reviewers can then
review each step separately.

When a PR merges into `main`, its commits are squashed into one commit. Write meaningful commit messages as you
work to help reviewers follow the change. The squash commit message is the one that stays in the history of
`main`, so use it to summarize the whole PR. If you want individual changes to appear as separate commits on
`main`, give each change its own PR in a GitHub stack. Each merged PR contributes one squash commit.

#### Contribution Process

To make a successful contribution, please follow these steps:

1. **Clone the Repository**: Start by cloning the repository.

2. **Create a Private Branch**: Name your branch with the following format: <user-name>/<change-name>

3. **Make Your Changes**:
   - Implement your changes, ensuring that you match the existing coding style and documentation conventions.
   - Write unit tests for your code to ensure it is functional and reliable.

4. **Write a Clear Commit Message**:
   Write a concise and informative commit message summarizing your changes.

5. **Push to your Branch**: Push your changes to your branch.

6. **Submit a Pull Request (PR)**:
   Open a pull request from your branch against the main repository.

### Review Process

Our team will review your proposed changes as soon as possible. Since our tools are complex and cover a wide range of
use cases, we may request additional modifications. This helps ensure that your contribution meets our quality
standards, is generally applicable, and doesn’t negatively impact other use cases or maintainability.

Thank you for helping us improve this project! We value your effort and commitment.
