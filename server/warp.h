/* 9front's affine warp, which drawterm's draw.h does not have. */
typedef struct Warp Warp;

enum {
	BGR15	= CHAN4(CIgnore, 1, CBlue, 5, CGreen, 5, CRed, 5),

	WFintupscale	= 1,	/* integer upscaling */
	WFidentity	= 2,	/* identity mapping */
};

struct Warp
{
	long	m[3][3];
	int	flags;		/* set by mkwarp(2). do not touch */
};

void	werrstr(char*, ...);
void	memaffinewarp(Memimage*, Point, Rectangle, Memimage*, Point, Memimage*, Point, Warp*, int, int);
void	memlaffinewarp(Memimage*, Point, Rectangle, Memimage*, Point, Memimage*, Point, Warp*, int, int);
