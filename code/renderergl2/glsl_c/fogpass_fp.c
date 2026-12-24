const char *fallbackShader_fogpass_fp =
"uniform vec4  u_Color;\n"
"\n"
"varying float var_Scale;\n"
"\n"
#ifdef WOLF
"uniform int   u_FogMode;\n"
#endif /* WOLF */
"\n"
"void main()\n"
"{\n"
"	gl_FragColor = u_Color;\n"
"	gl_FragColor.a = sqrt(clamp(var_Scale, 0.0, 1.0));\n"
#ifdef WOLF
"	if (u_FogMode == 1)\n"
"		gl_FragColor.a = clamp(var_Scale, 0.0, 1.0);\n"
"	else if (u_FogMode == 2)\n"
"		gl_FragColor.a = 1.0 - exp(-max(var_Scale, 0.0));\n"
#endif /* WOLF */
"}\n"
;
