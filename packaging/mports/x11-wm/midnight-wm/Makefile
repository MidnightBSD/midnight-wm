PORTNAME=	midnight-wm
PORTVERSION=	0.1.8
CATEGORIES=	x11-wm
MASTER_SITES=	https://github.com/MidnightBSD/midnight-wm/releases/download/v${PORTVERSION}/

MAINTAINER=	ports@MidnightBSD.org
COMMENT=	Warp-inspired X11 desktop shell and window manager
WWW=		https://github.com/MidnightBSD/midnight-wm

LICENSE=	bsd2
LICENSE_FILE=	${WRKSRC}/LICENSE

LIB_DEPENDS=	libsoup-3.0.so:devel/libsoup3 \
		libcmark.so:textproc/cmark \
		libical.so:devel/libical \
		libjson-glib-1.0.so:devel/json-glib \
		libxcb-icccm.so:x11/xcb-util-wm \
		libxcb-keysyms.so:x11/xcb-util-keysyms \
		libgarcon-1.so:sysutils/garcon \
		libsqlite3.so:databases/sqlite3 \
		libpoppler-glib.so:graphics/poppler-glib \
		libgstreamer-1.0.so:multimedia/gstreamer1 \
		libgstvideo-1.0.so:multimedia/gstreamer1-plugins \
		libpipewire-0.3.so:multimedia/pipewire
BUILD_RUN_DEPENDS=	dbus-run-session:devel/dbus
TEST_DEPENDS=	Xvfb:x11-servers/xorg-server@xvfb \
		Xorg:x11-servers/xorg-server@xorg \
		xrandr:x11/xrandr \
		xauth:x11/xauth \
		xdotool:x11/xdotool \
		wmctrl:x11/wmctrl-fork \
		xprop:x11/xprop \
		xwininfo:x11/xwininfo
RUN_DEPENDS=	picom:x11-wm/picom \
		pkexec:sysutils/polkit \
		${LOCALBASE}/libexec/gvfsd-trash:filesystems/gvfs \
		${LOCALBASE}/libexec/xdg-desktop-portal:deskutils/xdg-desktop-portal \
		${LOCALBASE}/libexec/xdg-desktop-portal-gtk:x11/xdg-desktop-portal-gtk \
		${LOCALBASE}/share/backgrounds/midnightbsd/mnbsd_bg_purple.png:x11-themes/midnightbsd-backgrounds

USES=		cmake:testing compiler:c++23-lang desktop-file-utils gnome localbase \
		pkgconfig xorg
USE_GNOME=	cairo glib20 pango gdkpixbuf gtk30 librsvg2:run
USE_XORG=	ice sm xcb
INSTALLS_ICONS=	yes

# The 0.1.8 release predates the screen sharing portal.
.if ${PORTVERSION} == 0.1.8
PLIST_SUB+=	PORTAL_MEDIA="@comment "
.else
CMAKE_ON+=	REQUIRE_PORTAL_MEDIA
PLIST_SUB+=	PORTAL_MEDIA=""
.endif

OPTIONS_DEFINE=	XSCREENSAVER
OPTIONS_DEFAULT=	XSCREENSAVER
XSCREENSAVER_DESC=	Keep the screen saver idle while applications inhibit idle

XSCREENSAVER_RUN_DEPENDS=	xscreensaver-command:x11/nightsaver

.include <bsd.port.mk>
