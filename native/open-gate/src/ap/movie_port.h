/* GPL-3.0. Serial native menu-startup registration bridge. */
#ifndef OG_MOVIE_PORT_H
#define OG_MOVIE_PORT_H
enum og_menu_registry {
    OG_REG_leaf, OG_REG_option, OG_REG_profile, OG_REG_page,
    OG_REG_primary, OG_REG_secondary, OG_REG_parent, OG_REG_canonical,
    OG_REG_COUNT
};
void og_movie_register(enum og_menu_registry, void *);
int og_movie_menu_installed(void);
#endif
