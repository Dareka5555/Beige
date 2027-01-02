# The self-hosted runner's job-started check (ACTIONS_RUNNER_HOOK_JOB_STARTED), on
# the owner's server. The runner runs the copy beside it, never this file from a
# checkout. It refuses every job but the weekly build's on master: the repository is
# public, and a pull request could ask for this runner. When this script fails,
# GitHub's runner runs none of the job's steps.
$ErrorActionPreference = 'Stop'
$want = [ordered]@{
    GITHUB_REPOSITORY   = 'BeigeEmu/Beige'
    GITHUB_WORKFLOW_REF = 'BeigeEmu/Beige/.github/workflows/weekly.yml@refs/heads/master'
    GITHUB_REF          = 'refs/heads/master'
    GITHUB_JOB          = 'haiku'
}
foreach ($name in $want.Keys) {
    $is = [Environment]::GetEnvironmentVariable($name)
    if ($is -cne $want[$name]) { [Console]::WriteLine("Refused: $name is '$is'"); exit 1 }
}
$trigger = [Environment]::GetEnvironmentVariable('GITHUB_EVENT_NAME')
if ($trigger -cne 'schedule' -and $trigger -cne 'workflow_dispatch') { [Console]::WriteLine("Refused: event '$trigger'"); exit 1 }
[Console]::WriteLine('Accepted: the weekly build on master')
exit 0
