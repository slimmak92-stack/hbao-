#pragma once

typedef int RwBool;
typedef int RwInt32;
typedef unsigned int RwUInt32;

enum RwRenderState
{
	rwRENDERSTATEZWRITEENABLE = 7,
	rwRENDERSTATEALPHATESTFUNCTION = 21,
	rwRENDERSTATEALPHATESTFUNCTIONREF = 22,
};

enum RwAlphaTestFunction
{
	rwALPHATESTFUNCTIONLESS = 2,
	rwALPHATESTFUNCTIONGREATEREQUAL = 5,
};
