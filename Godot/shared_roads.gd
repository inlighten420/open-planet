# Shared road work: the slow part of a first visit (laying the streets, solving the road heights) is done once by the
# first player there, then shared, so everyone after loads that place ready-made.
#   - Before an area is built: its shared work is asked of GitHub (a public release asset, named by the 2 km grid square,
#     the piece size and the road code's stamp: GeodriveWorld.shared_work_name). Found: each file checked against the
#     zip's own list (name, size, sha256) and put in Cache/roads, where the build reads it as if made here. Not found, or
#     no answer in FETCH_SECONDS: built as always. The world's own fingerprints still check every file before it is used,
#     so a file that doesn't fit this map or this build is simply worked out again.
#   - After: if the player said yes to sharing (the first start asks) and the area's road work was worked out on this load,
#     it is zipped with that list and sent to the relay, which checks it and puts it on GitHub. In the background; nothing
#     waits on it. Only roads made from open map data are in it: nothing about the player.
# Nothing is ever sent unless the player said yes, and only on uncapped internet (uncapped()); downloading shares nothing.
extends Node

const STORE := "https://github.com/inlighten420/open-planet-roads/releases/download/%s/%s.zip"	# (the release, the name)
const RELAY := "https://open-planet-relay.inlighten.workers.dev/upload"	# the relay (a Cloudflare Worker: Tools/relay); --relay=<url> for tests
const FETCH_SECONDS := 8.0
const MAX_FILE := 64 * 1024 * 1024

var main: Node
var relay := RELAY
var enabled := true	# (off in tests unless --sharedroads)
var _round := 0	# (each area asked for: an answer for an older one is dropped)
var _upload_name := ""	# (the area waiting to be ready, to send its work when it is)
var _fetched := {}	# (names fetched this session: work read from the store is never sent back)


# Before the area at lat, lon is built: Then.call() once its shared work is in, or isn't to be had (never more than
# FETCH_SECONDS); straight away when sharing is off
func fetch(world: Object, lat: float, lon: float, then: Callable) -> void:
	_round += 1
	_upload_name = ""
	if not enabled:
		then.call()
		return
	var round := _round
	var name: String = world.shared_work_name(lat, lon)
	var url := STORE % [release_for(name), name]
	var request := HTTPRequest.new()
	request.timeout = FETCH_SECONDS
	request.max_redirects = 8
	add_child(request)
	var started := Time.get_ticks_msec()
	request.request_completed.connect(func(result: int, code: int, _headers: PackedStringArray, body: PackedByteArray):
		request.queue_free()
		if round != _round:
			return
		var note := ""
		if result == HTTPRequest.RESULT_SUCCESS and code == 200:
			var put := _unpack(body)
			note = "%d files from GitHub (%.1f MB)" % [put, body.size() / 1048576.0] if put > 0 else "a zip that didn't check out: built here"
			if put > 0:
				_fetched[name] = true
		elif result == HTTPRequest.RESULT_SUCCESS:
			note = "none yet (%d): built here" % code
		else:
			note = "no answer (%d): built here" % result
		print("Geodrive: [Shared] %s: %s, %.1f s" % [name, note, (Time.get_ticks_msec() - started) / 1000.0])
		_upload_name = name
		then.call())
	if request.request(url) != OK:
		request.queue_free()
		_upload_name = name
		then.call()


# The release a name's work is kept in: one per road code and 1-degree square (a release holds at most 1000 files),
# code-<road code>-<lat floor>_<lon floor>, as the relay (Tools/relay/worker.js) works it out from the same name
static func release_for(name: String) -> String:
	var parts := RegEx.create_from_string("^(-?\\d+\\.\\d+)_(-?\\d+\\.\\d+)-(\\d+)km-([0-9a-f]{8})$").search(name)
	if parts == null:
		return ""
	return "code-%s-%d_%d" % [parts.get_string(4), floori(float(parts.get_string(1))), floori(float(parts.get_string(2)))]


# The zip's files put in Cache/roads, each checked against its list first; how many (0: none, the zip not used)
func _unpack(bytes: PackedByteArray) -> int:
	var path := OS.get_cache_dir().path_join("open-planet-shared.zip")
	var out := FileAccess.open(path, FileAccess.WRITE)
	if out == null:
		return 0
	out.store_buffer(bytes)
	out.close()
	var zip := ZIPReader.new()
	if zip.open(path) != OK:
		return 0
	var manifest: Variant = JSON.parse_string(zip.read_file("manifest.json").get_string_from_utf8()) if zip.file_exists("manifest.json") else null
	var files: Dictionary = manifest.get("files", {}) if manifest is Dictionary else {}
	var checked := {}
	for name in files:
		var entry: Variant = files[name]
		if not _good_name(name) or not (entry is Dictionary) or not zip.file_exists(name):
			zip.close()
			return 0
		var data := zip.read_file(name)
		var hashing := HashingContext.new()
		hashing.start(HashingContext.HASH_SHA256)
		hashing.update(data)
		if data.size() > MAX_FILE or data.size() != int(entry.get("bytes", -1)) or hashing.finish().hex_encode() != str(entry.get("sha256", "")):
			zip.close()
			return 0
		checked[name] = data
	zip.close()
	DirAccess.remove_absolute(path)
	var folder := GameSettings.cache_dir().path_join("roads")
	DirAccess.make_dir_recursive_absolute(folder)
	for name in checked:
		var part := folder.path_join(name + ".part")
		var file := FileAccess.open(part, FileAccess.WRITE)
		if file == null:
			continue
		file.store_buffer(checked[name])
		file.close()
		DirAccess.rename_absolute(part, folder.path_join(name))	# (whole or not at all)
	return checked.size()


# Only the road work's own two kinds of file, never a path: <box>-<key>.roadbin, laid<box>-streets.roadbin
static func _good_name(name: String) -> bool:
	var solve := RegEx.create_from_string("^[0-9a-f]{8}-[0-9a-f]{16}\\.roadbin$")
	var laid := RegEx.create_from_string("^laid[0-9a-f]{8}-streets\\.roadbin$")
	return solve.search(name) != null or laid.search(name) != null


func _process(_delta: float) -> void:
	if _upload_name == "" or main == null or main.world == null or not main.world.is_ready():
		return
	var name := _upload_name
	_upload_name = ""
	var work: Dictionary = main.world.get_start_work()
	if not work.get("new", false) or _fetched.has(name) or (main.settings.share_work != 1 and not main.shared_test) or relay == "":
		return
	# (uncapped internet only: Windows knows a phone's hotspot, mobile data and any network set as metered; on those, or
	# when it can't tell, nothing is sent: this place is simply not shared from here)
	var cost: int = GeodriveWorld.internet_cost()
	if not uncapped(cost):
		print("Geodrive: [Shared] %s not sent: the internet isn't uncapped as far as Windows knows (cost flags 0x%x)" % [name, cost])
		if main.hud:
			main.hud.set_status("Road sharing paused: this internet looks capped or metered, so nothing was uploaded", 6.0)
		return
	var zip := _pack(name, str(work.get("box", "")))
	if zip.is_empty():
		return
	if main.hud:
		main.hud.set_status("Sharing this place's roads with other players: uploading %.1f MB in the background. Thank you!" % (zip.size() / 1048576.0), 8.0)
	var request := HTTPRequest.new()
	request.timeout = 60.0
	add_child(request)
	request.request_completed.connect(func(result: int, code: int, _headers: PackedStringArray, body: PackedByteArray):
		request.queue_free()
		print("Geodrive: [Shared] %s sent: %s" % [name, ("%d %s" % [code, body.get_string_from_utf8().left(120)]) if result == HTTPRequest.RESULT_SUCCESS else "no answer (%d)" % result]))
	request.request_raw(relay, ["Content-Type: application/zip", "X-Road-Work: " + name, "User-Agent: Open-Planet/" + GameSettings.VERSION], HTTPClient.METHOD_POST, zip)
	print("Geodrive: [Shared] %s: sending this place's road work (%.1f MB)" % [name, zip.size() / 1048576.0])


# Uncapped as far as Windows knows: unrestricted, and not roaming, congested or near / over a data limit
static func uncapped(cost: int) -> bool:
	return (cost & 1) != 0 and (cost & 0xF0000) == 0


# The area's road work (its road solve and laid streets: the surfaces are left out, big and remade from these in seconds)
# as a zip with a list of each file's size and sha256
func _pack(name: String, box: String) -> PackedByteArray:
	var folder := GameSettings.cache_dir().path_join("roads")
	if box.length() != 8 or not DirAccess.dir_exists_absolute(folder):
		return PackedByteArray()
	var files := {}
	var listed := {}
	for file in DirAccess.get_files_at(folder):
		if (file.begins_with(box + "-") or file == "laid%s-streets.roadbin" % box) and _good_name(file):
			var data := FileAccess.get_file_as_bytes(folder.path_join(file))
			var hashing := HashingContext.new()
			hashing.start(HashingContext.HASH_SHA256)
			hashing.update(data)
			files[file] = data
			listed[file] = {"bytes": data.size(), "sha256": hashing.finish().hex_encode()}
	if files.is_empty():
		return PackedByteArray()
	var path := OS.get_cache_dir().path_join("open-planet-send.zip")
	var zip := ZIPPacker.new()
	if zip.open(path) != OK:
		return PackedByteArray()
	zip.start_file("manifest.json")
	zip.write_file(JSON.stringify({"name": name, "version": GameSettings.VERSION, "box": box, "files": listed}, "  ").to_utf8_buffer())
	zip.close_file()
	for file in files:
		zip.start_file(file)
		zip.write_file(files[file])
		zip.close_file()
	zip.close()
	var bytes := FileAccess.get_file_as_bytes(path)
	DirAccess.remove_absolute(path)
	return bytes
