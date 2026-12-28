# Customisations

This fork keeps a local Windows build of [Vector Evolved](https://github.com/rauwman/vector-evolved) on `custom`. Use PowerShell 7.4 or newer in the checkout. Player files and installation paths stay on your machine.

## Edit, build and play

Edit `src/` for the launcher and game hooks, `game-code/` for the module interface or `gpu/` for the renderer. The original Xbox game is a separate input. The compiler generates the game module locally.

~~~powershell
.\build-and-deploy.ps1 -BuildOnly
.\build-and-deploy.ps1 -Launch
~~~

The first command just builds. The second builds, installs and starts the launcher. Omit `-Launch` to leave the game closed. Close Vector Evolved before deploying. The default build is incremental and goes to `out\build\win-amd64\Release`. It uses the project’s patched SDK. Changes to the renderer inputs trigger an SDK build. Use `-RebuildSdk` to run that step explicitly. For shader edits, regenerate the relevant headers with the scripts in `gpu/` first.

The development build plays offline by default. The stock release updater is disabled so it cannot replace your build. Installation keeps the existing shortcuts, game package, settings, saves and scores. The script verifies the staged files and backup, then runs the launcher's headless setup. It rolls back the program files if preparation fails. A changed installation prints a restore command. For example, replace the ID here with the one from your run.

~~~powershell
.\build-and-deploy.ps1 -Restore 20261228-120000-000
~~~

Backups live under `Setup\Deployments` beside the install folder. The first backup contains the original program. Restoring creates another backup. Back up `user_data` separately for player progress.

## Experiment with FTLC

Run `.\build-ftlc.ps1 -Prepare` after the normal build, then `.\build-ftlc.ps1 -Fast -Launch` for changes to frame scheduling or motion smoothing. This builds a test executable beside a Clang host DLL, with its own settings and saves. See the [FTLC guide](ftlc/README.md) for the compiler split, benchmark commands and full-host port diagnostics.

## Bring in upstream changes

`origin` is the organisation fork. `upstream` is the original project. Commit your work on `custom` before a trial. Normal `git pull` follows the fork.

~~~powershell
.\update-upstream.ps1 -Check
.\update-upstream.ps1
~~~

The check fetches and lists new commits. The second command creates a sibling worktree ending in `--upstream-upgrade` only when needed. It rebases a trial branch onto the upstream tip and builds there without changing the installation. If Git reports conflicts, resolve them in the sibling, stage the resolutions and run `git rebase --continue` there. Rerun the second command in the original checkout to test again. Review the trial before accepting it. Keep personal files outside the disposable sibling.

~~~powershell
.\update-upstream.ps1 -Accept
.\build-and-deploy.ps1 -Launch
~~~

Acceptance checks both worktrees and the tested commit, creates a local backup branch, updates `custom`, pushes with an explicit lease and removes the trial. If the lease fails, review the remote changes before proceeding. Garden syncs when the worktree is added or removed. Deployment is a separate step.

## Local configuration

Use `git config --local --get-regexp '^vectorevolved\.'` to see the current paths. A fresh checkout needs these local settings.

~~~powershell
git config --local vectorEvolved.installDir 'PATH_TO_CONFIGURED_RECOMP_FOLDER'
git config --local vectorEvolved.sdkSource 'PATH_TO_PINNED_REXGLUE_SDK'
git config --local vectorEvolved.repoOps 'PATH_TO_REPO_OPS'
~~~

Use Visual Studio 2022 C++ Build Tools with Ninja, CMake, Python and Clang. A local LLVM toolchain in `build-sdk\llvm` takes precedence for the renderer. The renderer builder copies the clean SDK revision pinned by `tools\build-sdk.ps1` with its initialised submodules, then applies the patches to the copy. If the pin changes, supply the new reference checkout before rebuilding.

The game compiler can be built as described in [building.md](docs/building.md). For 1.9.0 the verified Windows release also supplies `compiler\gw2cc.exe` and `compiler\module\clang\*.h`. Place those in `tools\game-compiler\win-amd64\` and its `include\` subfolder respectively. Never commit local binaries, keys, game files or player data.
