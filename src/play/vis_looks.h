/* vis_looks.h: the names of the presets of the Phonk style, in the order of the tab. VIS_LOOKS is the one list for the
 * enum (vis_opts.h), the file values (vis_opts.c), the labels (vis_ui.c) and the table LOOKS (vis_phonk.c). The first
 * one is the default. A file value stays the same for all time, because the user has it in player-visualiser.conf. */
#ifndef CONQUEROR_VIS_LOOKS_H
#define CONQUEROR_VIS_LOOKS_H

#define VIS_LOOKS(X) \
    X(LIQUID, "liquid", "Liquid") X(HYPER, "hyper", "Hyper") X(NEON, "neon", "Neon") X(GRIN, "grin", "Grin") \
    X(TEXT, "text", "Text ring") X(HALO, "halo", "Halo") X(CHROME, "chrome", "Chrome") X(BUNNY, "bunny", "Bunny") \
    X(GHOST, "ghost", "Ghost") X(FROST, "frost", "Frost") X(HORN, "horn", "Horn") X(BAT, "bat", "Bat") \
    X(STAR, "star", "Star") X(BULL, "bull", "Bull") X(DEMON, "demon", "Demon") X(FLIP, "flip", "Upside down") \
    X(PLANET, "planet", "Planet") X(CROWN, "crown", "Crown") X(DIAMOND, "diamond", "Diamond") X(SHADOW, "shadow", "Shadow") \
    X(RONIN, "ronin", "Ronin") X(INFERNO, "inferno", "Inferno") X(SPIRIT, "spirit", "Spirit") X(IRIS, "iris", "Iris") \
    X(WATCHER, "watcher", "Watcher") X(STARE, "stare", "Stare") X(BLUEGRIN, "blue-grin", "Blue grin") \
    X(TOXICGRIN, "toxic-grin", "Toxic grin") X(DEEPGRIN, "deep-grin", "Deep grin") X(REDGRIN, "red-grin", "Red grin") \
    X(THORNS, "thorns", "Thorns") X(POISON, "poison", "Poison") X(ICE, "ice", "Ice") X(ROSE, "rose", "Rose") \
    X(VELVET, "velvet", "Velvet") X(FLARE, "flare", "Flare") X(LEAF, "leaf", "Leaf") X(CONFETTI, "confetti", "Confetti") \
    X(STORM, "storm", "Storm") X(CANDY, "candy", "Candy") X(AMETHYST, "amethyst", "Amethyst") X(NEBULA, "nebula", "Nebula") \
    X(AURORA, "aurora", "Aurora") X(GALAXY, "galaxy", "Galaxy") X(EMBER, "ember", "Ember") X(EMERALD, "emerald", "Emerald") \
    X(OCEAN, "ocean", "Ocean") X(LIME, "lime", "Lime") X(KING, "king", "Skull king") X(TIGER, "tiger", "Tiger") \
    X(RAGE, "rage", "Rage") X(VOID, "void", "Void")

#endif
