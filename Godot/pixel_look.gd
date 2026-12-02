# The pixel look (Settings > Picture > Picture style): the real world drawn as a pixel one.
#   - The 3D world is drawn small and shown as a grid of big, clean pixels (the game's own render scale does the drawing
#     small, so the graphics card fills a ninth or a sixteenth of the pixels; a layer over it then shows each small pixel as
#     one hard square). The menus, the map and the HUD are drawn over it at the screen's own sharpness.
#   - Every surface's photo texture is swapped for a small pixel one of the same name in textures_pixel (made from the
#     photo by Tools/make_pixel_textures.py, or drawn by hand: plain PNGs, open them in any pixel editor), read with hard
#     edges (each of its pixels a clean square on the ground; its smaller copies still used far off, so it doesn't
#     shimmer) and with no bumps (a flat normal map: the pixels are the detail).
# How big the pixels are goes by the picture's height in them (ROWS), so the look is the same on every screen, and each
# is a whole number of the screen's own pixels, so none is wider than its neighbour.
class_name PixelLook

const FOLDER := "res://textures_pixel/"
const NAMES := ["Normal", "Pixel (fine)", "Pixel", "Pixel (chunky)"]
const ROWS := [0, 450, 300, 225]	# the picture's height in big pixels, about

static var style := 0	# (0: the normal look)
static var forced := -1	# (--pixel=<0-3> on the command line: that style whatever the setting says, for pictures and tests)
static var _layer: CanvasLayer
static var _material: ShaderMaterial
static var _flat: ImageTexture
static var _watching := false


static func on() -> bool:
	return style > 0


# The style set (from the settings, as they are applied): the picture's size, the layer of big pixels, and the surfaces'
# textures when the look itself is switched on or off
static func apply(window: Window, wanted: int) -> void:
	var before := on()
	style = clampi(forced if forced >= 0 else wanted, 0, ROWS.size() - 1)
	if on():
		var size := Vector2(window.size)
		var pixel := maxi(1, roundi(size.y / ROWS[style]))	# (the screen's pixels to a big one)
		window.scaling_3d_mode = Viewport.SCALING_3D_MODE_BILINEAR
		window.scaling_3d_scale = 1.0 / pixel
		if _layer == null:
			_make_layer()
			window.add_child.call_deferred(_layer)
		# (the grid the world was drawn on: the engine cuts the size down to whole pixels, as here)
		_material.set_shader_parameter("grid", Vector2(floorf(size.x / pixel), floorf(size.y / pixel)))
		_layer.visible = true
		if not _watching:
			_watching = true
			window.size_changed.connect(func(): if on(): apply(window, style))
	elif _layer:
		_layer.visible = false
	if before != on():
		GroundLook.refresh()
		RoadLook.refresh()
		BuildingLook.refresh()


# A surface's shader: as it is, or (the pixel look) its textures read with hard edges
static func shader(path: String) -> Shader:
	var plain: Shader = load(path)
	if not on():
		return plain
	var hard := Shader.new()
	hard.code = plain.code.replace("filter_linear_mipmap_anisotropic", "filter_nearest_mipmap")
	return hard


# A surface's colour texture: group "ground", kind "grass". The photo, or its pixel one when there is one
static func colour(group: String, kind: String) -> Texture2D:
	if on():
		# (a picture of that name in the textures_pixel folder beside the game comes first: draw your own there, in any
		# pixel editor, save, and F5 in the game shows it)
		var image: Image = null
		var loose := "%s/%s/%s.png" % [loose_folder(), group, kind]
		if FileAccess.file_exists(loose):
			image = Image.load_from_file(loose)
		var packed := "%s%s/%s.png" % [FOLDER, group, kind]
		if image == null and ResourceLoader.exists(packed):
			image = (load(packed) as Texture2D).get_image()
		if image:
			image.convert(Image.FORMAT_RGBA8)
			image.generate_mipmaps()	# (the smaller copies: far off each square is one colour, not a flicker of them)
			return ImageTexture.create_from_image(image)
	return load("res://textures/%s/%s_color.jpg" % [group, kind])


# The folder beside the game where your own pixel textures go
static func loose_folder() -> String:
	return OS.get_executable_path().get_base_dir().path_join("textures_pixel")


# The textures read again (F5, with the world): what you have just saved in the folder shows
static func reload() -> void:
	if on():
		GroundLook.refresh()
		RoadLook.refresh()
		BuildingLook.refresh()


# A surface's bumps: the photo's, or none
static func normal(group: String, kind: String) -> Texture2D:
	if not on():
		return load("res://textures/%s/%s_normal.jpg" % [group, kind])
	if _flat == null:
		var image := Image.create(4, 4, false, Image.FORMAT_RGB8)
		image.fill(Color(0.5, 0.5, 1.0))
		_flat = ImageTexture.create_from_image(image)
	return _flat


# The layer over the 3D world and under everything else: each pixel the world was drawn with shown as one hard square
# (read at its middle, where the stretched picture is exactly that pixel's colour)
static func _make_layer() -> void:
	_layer = CanvasLayer.new()
	_layer.layer = -5
	var rect := ColorRect.new()
	rect.set_anchors_preset(Control.PRESET_FULL_RECT)
	rect.mouse_filter = Control.MOUSE_FILTER_IGNORE
	var code := Shader.new()
	code.code = "shader_type canvas_item;\nuniform sampler2D screen : hint_screen_texture, filter_nearest;\nuniform vec2 grid = vec2(533.0, 300.0);\nvoid fragment() {\n\tCOLOR = vec4(texture(screen, (floor(SCREEN_UV * grid) + 0.5) / grid).rgb, 1.0);\n}\n"
	_material = ShaderMaterial.new()
	_material.shader = code
	rect.material = _material
	_layer.add_child(rect)
