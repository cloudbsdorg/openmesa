#version 450
// Nine fixed vertices, no vertex buffer: 0..2 the triangle, 3..8 the
// full-screen quad as two triangles.  The draw picks them by firstVertex.
layout(push_constant) uniform Pc { vec4 color; float z; } pc;
const vec2 pos[9] = vec2[](
	vec2(-0.5, -0.5), vec2(0.5, -0.5), vec2(-0.5, 0.5),
	vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0),
	vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));
void main()
{
	gl_Position = vec4(pos[gl_VertexIndex], pc.z, 1.0);
}
