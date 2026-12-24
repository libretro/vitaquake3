uniform vec4  u_Color;

varying float var_Scale;

#ifdef WOLF
uniform int   u_FogMode;
#endif // WOLF

void main()
{
	gl_FragColor = u_Color;
	gl_FragColor.a = sqrt(clamp(var_Scale, 0.0, 1.0));
#ifdef WOLF
	if (u_FogMode == 1)
		gl_FragColor.a = clamp(var_Scale, 0.0, 1.0);
	else if (u_FogMode == 2)
		gl_FragColor.a = 1.0 - exp(-max(var_Scale, 0.0));
#endif // WOLF
}
