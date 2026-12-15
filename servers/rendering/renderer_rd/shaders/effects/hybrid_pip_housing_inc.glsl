// Shared by the presentation-resolution HUD-less image and the independently
// sized depth/motion grid. All coordinates below are in OUTPUT pixels.
bool optic_housing(float value) {
	return value > 0.1 && value < 0.5;
}

// Keep the outer silhouette on the background path. A 16-pixel inset kept
// magnified motion from escaping the housing on rapid camera pans.
bool optic_interior(sampler2D mask_texture, ivec2 local, ivec2 extent) {
	const int inset = 16;
	const ivec2 dx = ivec2(inset, 0);
	const ivec2 dy = ivec2(0, inset);
	if (any(lessThan(local, ivec2(inset))) || any(greaterThanEqual(local, extent - ivec2(inset)))) {
		return false;
	}
	return texelFetch(mask_texture, local + dx, 0).r > 0.1 && texelFetch(mask_texture, local - dx, 0).r > 0.1 &&
			texelFetch(mask_texture, local + dy, 0).r > 0.1 && texelFetch(mask_texture, local - dy, 0).r > 0.1;
}
