# The road board over several areas: runs the game on each (headless, roads only) -Runs times (the solver's time budget makes each run
# differ a little), counts the problems of each kind and prints one table, a column per area, with the change from the last line for that
# area. A recipe has to improve its own problem and hurt nowhere: Monaco is the hardest, the others say whether a fix is general.
# An area that needs a map the game does not have (it would wait for a download prompt) is given -TimeoutMinutes and then skipped.
#   powershell Tools/road_board.ps1 -Label "what changed" [-Areas monaco,honolulu] [-Runs 3] [-Roads new]
param(
    [string]$Label = '',
    [string[]]$Areas = @('monaco', 'honolulu', 'london', 'newyork', 'capetown'),
    [int]$Runs = 3,
    [int]$TimeoutMinutes = 6,
    [string]$Godot = 'C:\Users\User\Downloads\Godot_v4.7.2-stable_win64.exe\Godot_v4.7.2-stable_win64_console.exe',
    [string]$Out = 'D:\GeodriveMaps\board',
    [string]$Roads = 'old'	# the road builder: old, or new (every street laid as a designed alignment first)
)
# name -> latitude, longitude, km of road round it
$Known = @{
    monaco   = @(43.7392, 7.4277, 3)
    honolulu = @(21.3069, -157.8583, 2)
    london   = @(51.5074, -0.1278, 2)
    newyork  = @(40.7580, -73.9855, 2)
    capetown = @(-33.9206, 18.4182, 2)
    vaduz    = @(47.1410, 9.5215, 2)
    hanoi    = @(21.0285, 105.8542, 2)
}
$Areas = @($Areas | ForEach-Object { $_ -split ',' } | Where-Object { $_ })	# (-Areas a,b,c on a command line arrives as one string)
$Project = Join-Path (Split-Path $PSScriptRoot) 'Godot'
New-Item -ItemType Directory -Force $Out | Out-Null
$Groups = @()
foreach ($Name in $Areas) {
    if (-not $Known.ContainsKey($Name)) { throw "unknown area $Name (known: $($Known.Keys -join ', '))" }
    $Lat, $Lon, $Km = $Known[$Name]
    $Files = @()
    for ($Run = 1; $Run -le $Runs; $Run++) {
        $File = Join-Path $Out "${Name}_$Run.json"
        if (Test-Path $File) { Remove-Item $File }
        $Arguments = @('--headless', '--fixed-fps', '60', '--path', $Project, '--', "--lat=$Lat", "--lon=$Lon", "--km=$Km", "--dumproads=$File", "--roads=$Roads")
        $Process = Start-Process $Godot -ArgumentList $Arguments -PassThru -RedirectStandardOutput NUL -WindowStyle Hidden
        if (-not $Process.WaitForExit($TimeoutMinutes * 60000)) {
            taskkill /PID $Process.Id /T /F | Out-Null	# (the console launcher and the game it started: only these, by id)
            Write-Host "  ${Name}: run $Run did not finish in $TimeoutMinutes minutes (does the game have this place's map?): skipped"
            break
        }
        if (Test-Path $File) { $Files += $File } else { Write-Host "  ${Name}: run $Run wrote no roads" }
    }
    if ($Files.Count -gt 0) { $Groups += "$Name=" + ($Files -join ',') }
}
if ($Groups.Count -eq 0) { throw 'no area gave any roads' }
python (Join-Path $PSScriptRoot 'road_board.py') $Label @Groups
