// Shared by the depth-of-field and motion-blur passes (Renderer/CameraEffects)
uniform vec2 u_NearFar;            // the camera's near and far planes

// Metres from the camera to what the depth buffer holds (a standard perspective projection; the sky = the far plane)
float LinearDepth(float d) {
    float n = u_NearFar.x, f = u_NearFar.y;
    float z = d * 2.0 - 1.0;
    return 2.0 * n * f / max(f + n - z * (f - n), 1e-6);
}
