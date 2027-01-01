/* persona_table.h: the titles, file groups, words and programs of the "What you are" classifier.
 * tools/persona/gen_tables.py wrote this file from tools/persona/spec.py. Do not edit it. Only persona.c
 * includes it. */
#ifndef CONQUEROR_PERSONA_TABLE_H
#define CONQUEROR_PERSONA_TABLE_H

enum { PG_c_cpp, PG_csharp, PG_java, PG_python, PG_js_ts, PG_web, PG_rust, PG_go, PG_shell, PG_sql, PG_lua, PG_php_ruby, PG_mobile, PG_lowlevel, PG_shader, PG_config, PG_notebook, PG_model, PG_dataset, PG_stats, PG_infra, PG_ai_agent, PG_dep_dir, PG_lock, PG_oss_meta, PG_build_meta, PG_dotfile, PG_binary, PG_gameengine, PG_mod, PG_rom, PG_gamesave, PG_minecraft, PG_diskimage, PG_exe, PG_archive, PG_torrent, PG_photo, PG_rawphoto, PG_png, PG_memeimg, PG_artproj, PG_vector, PG_model3d, PG_cad, PG_print3d, PG_font, PG_video, PG_videoproj, PG_subtitle, PG_audio, PG_lossless, PG_wav, PG_daw, PG_synth, PG_sheetmusic, PG_playlist, PG_ebook, PG_comic, PG_pdf, PG_worddoc, PG_sheet, PG_slides, PG_text, PG_markdown, PG_latex, PG_writing, PG_finance, PG_trading, PG_crypto, PG_security, PG_key, PG_log, PG_database, PG_backup, PG_email, PG_shortcut, PG_partial, PG_electronics, PG_gps, PG_anki, PG_chess, PG_astro, PG_bio, PG_dup, PG_screenshot, PG_camera, PG_episode, PG_app_install, PG_game_install, PG_COUNT };
enum { PS_files, PS_bytes, PS_dirs, PS_depth, PS_desktop, PS_downloads, PS_flat, PS_old, PS_recent, PS_dated, PS_repos, PS_commits, PS_own, PS_ai, PS_conv, PS_merge, PS_lazy, PS_subjlen, PS_night, PS_weekend, PS_watched, PS_watchdone, PS_games, PS_apps, PS_videomb, PS_drives, PS_tests, PS_projects, PS_codedays, PS_commitdays, PS_COUNT };

static const char *const pt_group_labels[PG_COUNT] = {
    "C and C++ files",
    "C# files",
    "Java and Kotlin files",
    "Python files",
    "JavaScript and TypeScript files",
    "web page files",
    "Rust files",
    "Go files",
    "shell scripts",
    "SQL files",
    "Lua files",
    "PHP and Ruby files",
    "mobile app files",
    "assembly and hardware description files",
    "shader files",
    "configuration files",
    "notebooks",
    "model weight files",
    "data files",
    "statistics files",
    "infrastructure files",
    "instruction files for coding tools",
    "dependency folders",
    "lock files",
    "open source project files",
    "build files",
    "dotfiles",
    "build output files",
    "game engine files",
    "game mod files",
    "ROM files",
    "game saves and replays",
    "Minecraft files",
    "disk images",
    "programs and installers",
    "archives",
    "torrent files",
    "photos",
    "RAW photos",
    "PNG pictures",
    "GIF and WebP pictures",
    "painting projects",
    "design files",
    "3D models",
    "CAD drawings",
    "3D print files",
    "fonts",
    "videos",
    "video projects",
    "subtitle files",
    "songs",
    "lossless songs",
    "WAV sounds",
    "music projects",
    "MIDI files and synth presets",
    "scores and tabs",
    "playlists",
    "e-books",
    "comic archives",
    "PDF files",
    "text documents",
    "spreadsheets",
    "presentations",
    "plain text files",
    "Markdown notes",
    "LaTeX files",
    "manuscripts",
    "accounting files",
    "trading scripts",
    "crypto wallet files",
    "security tool files",
    "keys and certificates",
    "log files",
    "databases",
    "backup files",
    "mail files",
    "shortcuts",
    "unfinished downloads",
    "electronics files",
    "GPS tracks",
    "flashcard decks",
    "chess games",
    "astronomy pictures",
    "science data files",
    "copies of files",
    "screenshots",
    "pictures from a phone or camera",
    "numbered episodes",
    "program folders",
    "games",
};
static const char *const pt_scalar_labels[PS_COUNT] = {
    "files",
    "",
    "folders",
    "",
    "items on the desktop",
    "items in Downloads",
    "",
    "",
    "",
    "",
    "Git repositories",
    "commits",
    "",
    "of the commits name a coding tool as co-author",
    "of the commits use the conventional format",
    "",
    "of the commit subjects have one or two words",
    "",
    "of the commits were made at night",
    "",
    "videos in the watch history",
    "",
    "installed games",
    "installed programs",
    "",
    "",
    "",
    "software projects",
    "days with changes to code in the last year",
    "days with commits in the last year",
};

/* sorted by name (strcmp), for a binary search */
static const struct { const char *name; short group; } pt_exts[484] = {
    { "3ds", PG_rom }, { "3mf", PG_print3d }, { "7z", PG_archive }, { "a", PG_binary }, { "aab", PG_mobile },
    { "aac", PG_audio }, { "accdb", PG_database }, { "aep", PG_videoproj }, { "afdesign", PG_vector }, { "afphoto", PG_vector },
    { "afpub", PG_vector }, { "ahk", PG_dotfile }, { "ai", PG_vector }, { "aif", PG_lossless }, { "aiff", PG_lossless },
    { "alac", PG_lossless }, { "als", PG_daw }, { "anki2", PG_anki }, { "ape", PG_lossless }, { "apk", PG_mobile },
    { "apkg", PG_anki }, { "appx", PG_exe }, { "arrow", PG_dataset }, { "arw", PG_rawphoto }, { "asc", PG_key },
    { "asm", PG_lowlevel }, { "ass", PG_subtitle }, { "astro", PG_web }, { "aup", PG_daw }, { "aup3", PG_daw },
    { "avi", PG_video }, { "azw", PG_ebook }, { "azw3", PG_ebook }, { "ba2", PG_mod }, { "backup", PG_backup },
    { "bak", PG_backup }, { "bam", PG_bio }, { "band", PG_daw }, { "bash", PG_shell }, { "bat", PG_shell },
    { "bib", PG_latex }, { "bkp", PG_backup }, { "blend", PG_model3d }, { "brd", PG_electronics }, { "bsa", PG_mod },
    { "bwproject", PG_daw }, { "bz2", PG_archive }, { "c", PG_c_cpp }, { "c4d", PG_model3d }, { "camproj", PG_videoproj },
    { "canvas", PG_markdown }, { "cap", PG_security }, { "cbr", PG_comic }, { "cbz", PG_comic }, { "cc", PG_c_cpp },
    { "cdr", PG_vector }, { "celtx", PG_writing }, { "cer", PG_key }, { "cfg", PG_config }, { "chd", PG_rom },
    { "cjs", PG_js_ts }, { "ckpt", PG_model }, { "class", PG_binary }, { "clip", PG_artproj }, { "cls", PG_latex },
    { "cmd", PG_shell }, { "colpkg", PG_anki }, { "conf", PG_config }, { "cpp", PG_c_cpp }, { "cpr", PG_daw },
    { "cr2", PG_rawphoto }, { "cr3", PG_rawphoto }, { "crdownload", PG_partial }, { "crt", PG_key }, { "cs", PG_csharp },
    { "cso", PG_rom }, { "csp", PG_artproj }, { "csproj", PG_csharp }, { "css", PG_web }, { "csv", PG_dataset },
    { "cue", PG_playlist }, { "cxx", PG_c_cpp }, { "dae", PG_model3d }, { "dart", PG_mobile }, { "db", PG_database },
    { "dem", PG_gamesave }, { "dff", PG_lossless }, { "djvu", PG_ebook }, { "dll", PG_binary }, { "dng", PG_rawphoto },
    { "doc", PG_worddoc }, { "dockerfile", PG_infra }, { "docx", PG_worddoc }, { "drp", PG_videoproj }, { "dsf", PG_lossless },
    { "dta", PG_stats }, { "dump", PG_database }, { "dwg", PG_cad }, { "dxf", PG_cad }, { "eml", PG_email },
    { "env", PG_config }, { "eps", PG_vector }, { "epub", PG_ebook }, { "erb", PG_php_ruby }, { "esm", PG_mod },
    { "esp", PG_mod }, { "ex4", PG_trading }, { "ex5", PG_trading }, { "exe", PG_exe }, { "exp", PG_binary },
    { "f3d", PG_cad }, { "fa", PG_bio }, { "fasta", PG_bio }, { "fastq", PG_bio }, { "fb2", PG_ebook },
    { "fbx", PG_model3d }, { "fcpxml", PG_videoproj }, { "fdx", PG_writing }, { "feather", PG_dataset }, { "fig", PG_vector },
    { "fish", PG_shell }, { "fit", PG_gps }, { "fits", PG_astro }, { "flac", PG_lossless }, { "flp", PG_daw },
    { "flv", PG_video }, { "fountain", PG_writing }, { "frag", PG_shader }, { "fts", PG_astro }, { "fxb", PG_synth },
    { "fxp", PG_synth }, { "fzz", PG_electronics }, { "gb", PG_rom }, { "gba", PG_rom }, { "gbc", PG_rom },
    { "gbr", PG_electronics }, { "gcm", PG_rom }, { "gcode", PG_print3d }, { "gd", PG_gameengine }, { "geojson", PG_gps },
    { "gguf", PG_model }, { "gif", PG_memeimg }, { "glb", PG_model3d }, { "glsl", PG_shader }, { "gltf", PG_model3d },
    { "gml", PG_gameengine }, { "gnmap", PG_security }, { "gnucash", PG_finance }, { "go", PG_go }, { "godot", PG_gameengine },
    { "gp", PG_sheetmusic }, { "gp3", PG_sheetmusic }, { "gp4", PG_sheetmusic }, { "gp5", PG_sheetmusic }, { "gpg", PG_key },
    { "gpx", PG_gps }, { "gradle", PG_java }, { "gz", PG_archive }, { "h", PG_c_cpp }, { "h5", PG_model },
    { "hccapx", PG_security }, { "hcl", PG_infra }, { "hdf5", PG_dataset }, { "heic", PG_photo }, { "heif", PG_photo },
    { "hex", PG_electronics }, { "hh", PG_c_cpp }, { "hlsl", PG_shader }, { "hpp", PG_c_cpp }, { "htm", PG_web },
    { "html", PG_web }, { "hxx", PG_c_cpp }, { "iam", PG_cad }, { "ifc", PG_cad }, { "iges", PG_cad },
    { "igs", PG_cad }, { "ilk", PG_binary }, { "img", PG_diskimage }, { "indd", PG_vector }, { "ini", PG_config },
    { "inl", PG_c_cpp }, { "ino", PG_electronics }, { "ipa", PG_mobile }, { "ipt", PG_cad }, { "ipynb", PG_notebook },
    { "iso", PG_diskimage }, { "java", PG_java }, { "jfif", PG_memeimg }, { "joblib", PG_model }, { "jpeg", PG_photo },
    { "jpg", PG_photo }, { "js", PG_js_ts }, { "json", PG_config }, { "jsonl", PG_dataset }, { "jsx", PG_js_ts },
    { "kdbx", PG_security }, { "kdenlive", PG_videoproj }, { "key", PG_slides }, { "kicad_pcb", PG_electronics }, { "kicad_sch", PG_electronics },
    { "kml", PG_gps }, { "kmz", PG_gps }, { "kra", PG_artproj }, { "kt", PG_java }, { "kts", PG_java },
    { "ld", PG_lowlevel }, { "less", PG_web }, { "lib", PG_binary }, { "litematic", PG_minecraft }, { "litemod", PG_mod },
    { "lnk", PG_shortcut }, { "log", PG_log }, { "logicx", PG_daw }, { "lrcat", PG_rawphoto }, { "lua", PG_lua },
    { "ly", PG_sheetmusic }, { "m3u", PG_playlist }, { "m3u8", PG_playlist }, { "m4a", PG_audio }, { "m4v", PG_video },
    { "ma", PG_model3d }, { "mat", PG_stats }, { "max", PG_model3d }, { "mb", PG_model3d }, { "mbox", PG_email },
    { "mca", PG_minecraft }, { "mcaddon", PG_minecraft }, { "mcfunction", PG_minecraft }, { "mcpack", PG_minecraft }, { "mcworld", PG_minecraft },
    { "md", PG_markdown }, { "mdb", PG_database }, { "mdp", PG_artproj }, { "mdx", PG_markdown }, { "mid", PG_synth },
    { "midi", PG_synth }, { "mjs", PG_js_ts }, { "mkv", PG_video }, { "mlt", PG_videoproj }, { "mmpz", PG_daw },
    { "mobi", PG_ebook }, { "mov", PG_video }, { "mp3", PG_audio }, { "mp4", PG_video }, { "mpeg", PG_video },
    { "mpg", PG_video }, { "mq4", PG_trading }, { "mq5", PG_trading }, { "mscx", PG_sheetmusic }, { "mscz", PG_sheetmusic },
    { "msg", PG_email }, { "msi", PG_exe }, { "msix", PG_exe }, { "musicxml", PG_sheetmusic }, { "n64", PG_rom },
    { "nbt", PG_minecraft }, { "nds", PG_rom }, { "nef", PG_rawphoto }, { "nes", PG_rom }, { "nki", PG_synth },
    { "nml", PG_playlist }, { "nmsv", PG_synth }, { "nomad", PG_infra }, { "npy", PG_dataset }, { "npz", PG_dataset },
    { "nse", PG_security }, { "nsp", PG_rom }, { "numbers", PG_sheet }, { "o", PG_binary }, { "obj", PG_binary },
    { "odp", PG_slides }, { "ods", PG_sheet }, { "odt", PG_worddoc }, { "ofx", PG_finance }, { "ogg", PG_audio },
    { "old", PG_backup }, { "onnx", PG_model }, { "opus", PG_audio }, { "ora", PG_artproj }, { "orf", PG_rawphoto },
    { "org", PG_markdown }, { "osk", PG_mod }, { "osp", PG_videoproj }, { "osr", PG_gamesave }, { "ost", PG_email },
    { "otf", PG_font }, { "ova", PG_diskimage }, { "ovf", PG_diskimage }, { "ovpn", PG_security }, { "p12", PG_key },
    { "package", PG_mod }, { "pages", PG_worddoc }, { "pak", PG_mod }, { "parquet", PG_dataset }, { "part", PG_partial },
    { "pb", PG_model }, { "pbxproj", PG_mobile }, { "pcap", PG_security }, { "pcapng", PG_security }, { "pce", PG_rom },
    { "pdb", PG_binary }, { "pdf", PG_pdf }, { "pds", PG_videoproj }, { "pem", PG_key }, { "pfx", PG_key },
    { "pgn", PG_chess }, { "php", PG_php_ruby }, { "pine", PG_trading }, { "pk3", PG_mod }, { "pkl", PG_model },
    { "pls", PG_playlist }, { "png", PG_png }, { "ppk", PG_key }, { "ppt", PG_slides }, { "pptx", PG_slides },
    { "prefab", PG_gameengine }, { "procreate", PG_artproj }, { "properties", PG_config }, { "prproj", PG_videoproj }, { "ps1", PG_shell },
    { "psb", PG_artproj }, { "psd", PG_artproj }, { "psm1", PG_shell }, { "pst", PG_email }, { "pt", PG_model },
    { "ptb", PG_sheetmusic }, { "pth", PG_model }, { "ptx", PG_daw }, { "pub", PG_key }, { "py", PG_python },
    { "pyc", PG_binary }, { "pyi", PG_python }, { "pyw", PG_python }, { "qbo", PG_finance }, { "qbw", PG_finance },
    { "qcow2", PG_diskimage }, { "qfx", PG_finance }, { "qif", PG_finance }, { "r", PG_stats }, { "raf", PG_rawphoto },
    { "rar", PG_archive }, { "rasi", PG_dotfile }, { "razor", PG_csharp }, { "rb", PG_php_ruby }, { "reason", PG_daw },
    { "replay", PG_gamesave }, { "rmd", PG_stats }, { "rofl", PG_gamesave }, { "rpgproject", PG_gameengine }, { "rpp", PG_daw },
    { "rs", PG_rust }, { "rst", PG_markdown }, { "rtf", PG_worddoc }, { "rvt", PG_cad }, { "rvz", PG_rom },
    { "rw2", PG_rawphoto }, { "s", PG_lowlevel }, { "safetensors", PG_model }, { "sai", PG_artproj }, { "sai2", PG_artproj },
    { "sas7bdat", PG_stats }, { "sass", PG_web }, { "sav", PG_gamesave }, { "sbs", PG_model3d }, { "sc2replay", PG_gamesave },
    { "sch", PG_electronics }, { "schem", PG_minecraft }, { "schematic", PG_minecraft }, { "scriv", PG_writing }, { "scss", PG_web },
    { "sdf", PG_bio }, { "ser", PG_astro }, { "sf2", PG_synth }, { "sfc", PG_rom }, { "sfz", PG_synth },
    { "sh", PG_shell }, { "shader", PG_shader }, { "shp", PG_gps }, { "sib", PG_sheetmusic }, { "sketch", PG_vector },
    { "skp", PG_cad }, { "sldasm", PG_cad }, { "sldprt", PG_cad }, { "sln", PG_csharp }, { "smc", PG_rom },
    { "smd", PG_rom }, { "so", PG_binary }, { "song", PG_daw }, { "spp", PG_model3d }, { "sql", PG_sql },
    { "sqlite", PG_database }, { "sqlite3", PG_database }, { "srm", PG_gamesave }, { "srt", PG_subtitle }, { "ssa", PG_subtitle },
    { "state", PG_gamesave }, { "step", PG_cad }, { "stl", PG_print3d }, { "storyboard", PG_mobile }, { "stp", PG_cad },
    { "sty", PG_latex }, { "sub", PG_subtitle }, { "sv", PG_lowlevel }, { "svelte", PG_web }, { "svg", PG_vector },
    { "swift", PG_mobile }, { "tar", PG_archive }, { "tcx", PG_gps }, { "tex", PG_latex }, { "tf", PG_infra },
    { "tflite", PG_model }, { "tfvars", PG_infra }, { "tg", PG_sheetmusic }, { "tgz", PG_archive }, { "tib", PG_backup },
    { "tmp", PG_partial }, { "toml", PG_config }, { "torrent", PG_torrent }, { "tres", PG_gameengine }, { "ts", PG_js_ts },
    { "ts4script", PG_mod }, { "tscn", PG_gameengine }, { "tsv", PG_dataset }, { "tsx", PG_js_ts }, { "ttf", PG_font },
    { "txf", PG_finance }, { "txt", PG_text }, { "uasset", PG_gameengine }, { "umap", PG_gameengine }, { "unity", PG_gameengine },
    { "unitypackage", PG_gameengine }, { "url", PG_shortcut }, { "usd", PG_model3d }, { "usdz", PG_model3d }, { "v", PG_lowlevel },
    { "vcf", PG_bio }, { "vdi", PG_diskimage }, { "veg", PG_videoproj }, { "vert", PG_shader }, { "vhd", PG_diskimage },
    { "vhdl", PG_lowlevel }, { "vhdx", PG_diskimage }, { "vmdk", PG_diskimage }, { "vpk", PG_mod }, { "vstpreset", PG_synth },
    { "vtt", PG_subtitle }, { "vue", PG_web }, { "w3g", PG_gamesave }, { "wad", PG_mod }, { "wallet", PG_crypto },
    { "wav", PG_wav }, { "wbfs", PG_rom }, { "webm", PG_video }, { "webp", PG_memeimg }, { "wfp", PG_videoproj },
    { "wgsl", PG_shader }, { "wma", PG_audio }, { "wmv", PG_video }, { "woff", PG_font }, { "woff2", PG_font },
    { "wotreplay", PG_gamesave }, { "wv", PG_lossless }, { "xaml", PG_csharp }, { "xcf", PG_artproj }, { "xci", PG_rom },
    { "xd", PG_vector }, { "xib", PG_mobile }, { "xls", PG_sheet }, { "xlsm", PG_sheet }, { "xlsx", PG_sheet },
    { "xml", PG_config }, { "xmp", PG_rawphoto }, { "xz", PG_archive }, { "yaml", PG_config }, { "yar", PG_security },
    { "yara", PG_security }, { "yml", PG_config }, { "yyp", PG_gameengine }, { "z64", PG_rom }, { "zip", PG_archive },
    { "zpr", PG_model3d }, { "zsh", PG_shell }, { "zst", PG_archive }, { "ztl", PG_model3d },
};
static const struct { const char *name; short group; } pt_files[69] = {
    { ".aider.conf.yml", PG_ai_agent }, { ".bashrc", PG_dotfile }, { ".clinerules", PG_ai_agent }, { ".cursorrules", PG_ai_agent }, { ".gitconfig", PG_dotfile },
    { ".gitignore", PG_build_meta }, { ".gitlab-ci.yml", PG_infra }, { ".inputrc", PG_dotfile }, { ".tmux.conf", PG_dotfile }, { ".vimrc", PG_dotfile },
    { ".wezterm.lua", PG_dotfile }, { ".windsurfrules", PG_ai_agent }, { ".zshrc", PG_dotfile }, { "agents.md", PG_ai_agent }, { "alacritty.toml", PG_dotfile },
    { "ansible.cfg", PG_infra }, { "build.gradle", PG_build_meta }, { "bun.lockb", PG_lock }, { "cargo.lock", PG_lock }, { "cargo.toml", PG_build_meta },
    { "changelog.md", PG_oss_meta }, { "chart.yaml", PG_infra }, { "claude.local.md", PG_ai_agent }, { "claude.md", PG_ai_agent }, { "cmakelists.txt", PG_build_meta },
    { "code_of_conduct.md", PG_oss_meta }, { "codeowners", PG_oss_meta }, { "compose.yaml", PG_infra }, { "compose.yml", PG_infra }, { "composer.lock", PG_lock },
    { "config.fish", PG_dotfile }, { "contributing.md", PG_oss_meta }, { "copilot-instructions.md", PG_ai_agent }, { "docker-compose.yaml", PG_infra }, { "docker-compose.yml", PG_infra },
    { "dockerfile", PG_infra }, { "funding.yml", PG_oss_meta }, { "gemfile.lock", PG_lock }, { "gemini.md", PG_ai_agent }, { "go.mod", PG_build_meta },
    { "go.sum", PG_lock }, { "init.lua", PG_dotfile }, { "init.vim", PG_dotfile }, { "jenkinsfile", PG_infra }, { "keystore.json", PG_crypto },
    { "kitty.conf", PG_dotfile }, { "kustomization.yaml", PG_infra }, { "license", PG_oss_meta }, { "license.md", PG_oss_meta }, { "license.txt", PG_oss_meta },
    { "llms.txt", PG_ai_agent }, { "makefile", PG_build_meta }, { "meson.build", PG_build_meta }, { "package-lock.json", PG_lock }, { "package.json", PG_build_meta },
    { "pnpm-lock.yaml", PG_lock }, { "poetry.lock", PG_lock }, { "pom.xml", PG_build_meta }, { "pyproject.toml", PG_build_meta }, { "requirements.txt", PG_build_meta },
    { "security.md", PG_oss_meta }, { "seed.txt", PG_crypto }, { "setup.py", PG_build_meta }, { "starship.toml", PG_dotfile }, { "tsconfig.json", PG_build_meta },
    { "uv.lock", PG_lock }, { "vagrantfile", PG_infra }, { "wallet.dat", PG_crypto }, { "yarn.lock", PG_lock },
};
static const struct { const char *name; short group; } pt_dirs[22] = {
    { ".aider", PG_ai_agent }, { ".cargo", PG_dep_dir }, { ".claude", PG_ai_agent }, { ".codex", PG_ai_agent }, { ".continue", PG_ai_agent },
    { ".cursor", PG_ai_agent }, { ".gradle", PG_dep_dir }, { ".m2", PG_dep_dir }, { ".next", PG_dep_dir }, { ".nuxt", PG_dep_dir },
    { ".tox", PG_dep_dir }, { ".venv", PG_dep_dir }, { ".windsurf", PG_ai_agent }, { "__pycache__", PG_dep_dir }, { "bower_components", PG_dep_dir },
    { "env", PG_dep_dir }, { "node_modules", PG_dep_dir }, { "packages", PG_dep_dir }, { "site-packages", PG_dep_dir }, { "target", PG_dep_dir },
    { "vendor", PG_dep_dir }, { "venv", PG_dep_dir },
};

static const char *const pt_words[947] = {
    "1080p", "1920x1080", "192khz", "2160p", "24bit", "3840x2160", "4k", "5e", "720p", "808", "96khz", "abstract",
    "activator", "activity", "admin", "agenda", "agent", "agents", "aimbot", "airdrop", "album", "albums", "alloc",
    "amd64", "amv", "amzn", "analysis", "android", "animation", "anime", "anki", "ansible", "answer", "anthropic",
    "apex", "api", "app", "application", "arch", "archive", "archives", "arduino", "areas", "artist", "arxiv",
    "asm", "assembly", "assets", "assignment", "assignments", "astro", "atmos", "attendance", "audacity", "audit",
    "author", "autocad", "autoexec", "automatic1111", "baby", "backend", "background", "backgrounds", "backtest",
    "backup", "backups", "bake", "balance", "band", "banner", "based", "bass", "batch", "battlemap", "bd", "beat",
    "beats", "benchy", "bias", "bibliography", "bill", "bills", "bin", "binance", "bios", "birthday", "bitcoin",
    "blender", "blog", "bluray", "boarding", "bold", "bolt", "book", "booking", "books", "bootcamp", "booter",
    "bootleg", "bootloader", "bounce", "bpm", "bracket", "brand", "branding", "brazzers", "bread", "breadboard",
    "brief", "brochure", "broker", "broll", "brrip", "brush", "brushes", "btc", "budget", "build", "bukkit", "burp",
    "bypass", "cake", "calibre", "campaign", "canon", "catppuccin", "cemu", "certificate", "changelog", "channel",
    "chapter", "character", "chart", "charts", "chatgpt", "cheat", "cheats", "checkpoint", "checkpoints", "chess",
    "chicken", "chords", "christmas", "cisco", "citation", "citations", "class", "claude", "cleaned", "client",
    "clients", "clips", "codex", "coinbase", "collection", "college", "collision", "comfyui", "commission",
    "commissions", "common", "compilation", "compiler", "complete", "components", "concept", "conference", "config",
    "contract", "contributing", "controlnet", "cookbook", "copilot", "copy", "core", "course", "coursera",
    "courses", "coursework", "cover", "cpy", "crack", "cracked", "crate", "cringe", "crosshair", "cs2", "csgo",
    "ctf", "cura", "curriculum", "cursed", "cursor", "cv", "cve", "dad", "daily", "dank", "darks", "dashboard",
    "datapack", "dataset", "datasets", "datasheet", "davinci", "ddos", "debian", "deck", "defi", "deliverables",
    "deluxe", "demo", "demos", "deploy", "deployment", "dhcp", "diary", "diffusion", "dinner", "discography",
    "dissertation", "dist", "dividends", "dnd", "dns", "docker", "docs", "dodi", "dolphin", "dota", "dotfiles",
    "doujin", "download", "downloads", "dracula", "draft", "drawing", "drawings", "driver", "drumkit", "drums",
    "dsd", "dts", "dual", "dump", "dungeon", "duolingo", "eda", "edited", "edition", "edits", "elevation",
    "embeddings", "emotes", "emulator", "emulators", "enb", "enclosure", "ender", "endgame", "enemy", "epic",
    "episode", "epoch", "epub", "erai", "esp32", "essay", "estimate", "eth", "ethereum", "eval", "exam", "examples",
    "exams", "expense", "expenses", "experiment", "exploit", "exploits", "export", "extended", "fabric", "fallout",
    "family", "fanart", "fap", "feat", "fedora", "figures", "filament", "final", "final2", "finetune", "firewall",
    "firmware", "fiscal", "fitgirl", "fixed", "flac", "flashcards", "flats", "flight", "floorplan", "flutter",
    "flyer", "font", "fonts", "footage", "footer", "forecast", "forex", "forge", "form", "forms", "fortnite",
    "fragment", "french", "frontend", "funny", "galaxy", "game", "gamecube", "gamejam", "games", "garmin", "gba",
    "gerber", "german", "gig", "gog", "goon", "governance", "gpo", "gpt", "grabber", "gradebook", "grading",
    "gradle", "grafana", "grammar", "grandma", "grant", "greatest", "gruvbox", "gst", "guest", "guitar", "gym",
    "h264", "hack", "hacks", "handoff", "hdr", "hdri", "hdtv", "helm", "helper", "helpers", "hentai", "hevc",
    "highlights", "hihat", "hiragana", "hires", "hits", "holiday", "homeassistant", "homebrew", "homelab",
    "homework", "hooks", "horriblesubs", "hosts", "hotel", "hr", "hsk", "htb", "hyprland", "i3", "icon", "icons",
    "ideas", "illustration", "img2img", "inbox", "include", "index", "indicator", "inference", "injector",
    "install", "installer", "instrumental", "insurance", "interview", "intro", "inventory", "invoice", "invoices",
    "ios", "italic", "itinerary", "jam", "japanese", "jav", "jellyfin", "jenkins", "jlpt", "journal", "judas",
    "k8s", "kaggle", "kali", "kanji", "kernel", "keygen", "kick", "kids", "kit", "kms", "korean", "kpi",
    "kubernetes", "lab", "landscape", "latest", "launcher", "layout", "league", "lease", "lecture", "lectures",
    "ledger", "lesson", "lessons", "letter", "level", "levels", "lewd", "lexer", "lib", "library", "license",
    "lichess", "light", "lightroom", "lights", "lineart", "linkedin", "linker", "linux", "live", "llm", "lmao",
    "loader", "loadorder", "login", "logo", "logos", "logs", "lol", "loop", "loops", "lora", "loras", "lossless",
    "lovable", "lut", "luts", "lyrics", "m31", "m42", "macro", "macros", "main", "maintainers", "malware", "mame",
    "manga", "manhwa", "manifest", "manjaro", "manuscript", "marathon", "mashup", "master", "masterclass",
    "material", "materials", "mcp", "meal", "meeting", "meme", "memes", "memo", "menu", "mesh", "metamask",
    "metasploit", "midjourney", "midterm", "minecraft", "miner", "mining", "mint", "minutes", "mirror", "misc",
    "mix", "mixdown", "mixtape", "mockup", "mockups", "mod", "model", "models", "modpack", "mods", "module", "mom",
    "mount", "mutex", "n64", "nas", "navbar", "nebula", "neovim", "netflix", "network", "new", "next", "nexus",
    "nfo", "nft", "nginx", "nikon", "nintendo", "nixos", "nmap", "notebook", "notebooks", "notes", "novel",
    "nozzle", "nsfw", "nude", "nudes", "nvim", "nyaa", "obs", "obsidian", "oc", "offer", "offline", "old",
    "onboarding", "onlyfans", "openai", "opening", "openings", "optifine", "options", "oscp", "ost", "outline",
    "outputs", "outro", "ova", "overlay", "overlays", "overwatch", "pack", "pages", "painting", "palette", "pandas",
    "paper", "papers", "parser", "part", "parts", "party", "pass", "passport", "patch", "pathfinder", "payload",
    "payloads", "payroll", "pcb", "pcsx2", "pentest", "pepe", "personal", "physics", "piano", "pihole", "pipeline",
    "pivot", "plan", "player", "plex", "plot", "plots", "plugin", "podcast", "poem", "poems", "poetry", "policy",
    "polybar", "porn", "pornhub", "portable", "portfolio", "portrait", "portraits", "poster", "prefab", "premiere",
    "presale", "presentation", "presets", "print", "printable", "prints", "prod", "program", "projects",
    "prometheus", "prompt", "prompts", "proper", "proposal", "proxmox", "proxy", "prusa", "ps2", "psx", "public",
    "pwn", "quarterly", "quiz", "quote", "r34", "rainmeter", "ranked", "rarbg", "raspberry", "rat", "raw", "react",
    "reaction", "real", "receipt", "receipts", "recipe", "recipes", "recon", "reconciliation", "recording", "reel",
    "reels", "ref", "reference", "references", "refs", "regression", "regular", "rehearsal", "rekordbox", "release",
    "releases", "remaster", "remix", "remux", "render", "renders", "repack", "repertoire", "replay", "report",
    "reshade", "resourcepack", "resources", "results", "resume", "retainer", "retroarch", "reversing", "review",
    "reviewer", "revised", "revision", "revit", "rice", "ride", "rig", "rigged", "rip", "roadmap", "rockyou", "rom",
    "roms", "router", "routes", "routine", "rss", "rubric", "rule34", "run", "ryujinx", "s01", "s02", "s03", "sacd",
    "sample", "samples", "sans", "sauce", "save", "saves", "scan", "scanlation", "scanned", "scene", "scenes",
    "schedule", "schematic", "school", "screenplay", "scrim", "script", "scripts", "sculpt", "sdxl", "season",
    "section", "seed", "semester", "sensor", "sequence", "serato", "series", "serif", "serum", "server", "servers",
    "session", "setlist", "sets", "settings", "setup", "shaderpack", "shaders", "shellcode", "shitpost", "shoot",
    "shorts", "shownotes", "signed", "sims", "single", "sketch", "sketches", "skidrow", "skin", "skins", "skyrim",
    "snare", "snes", "socket", "solana", "soldering", "solidworks", "song", "songs", "sony", "sorted", "soundtrack",
    "spanish", "spec", "spigot", "sponsor", "spoofer", "sprite", "sprites", "src", "stable", "stack", "stacked",
    "staging", "stakeholder", "statement", "statements", "static", "stealer", "steam", "stems", "stm32", "stocks",
    "stories", "story", "strategy", "strava", "stream", "students", "stuff", "styles", "subsplease",
    "supplementary", "switch", "syllabus", "synopsis", "syscall", "tab", "tabs", "tactics", "tailwind", "take",
    "tax", "taxes", "telescope", "template", "templates", "terraform", "test", "tests", "texture", "textures",
    "theme", "themes", "thesis", "thingiverse", "thread", "thumbnail", "thumbnails", "ticket", "tickets", "tiktok",
    "tilemap", "tileset", "timeline", "timesheet", "todo", "token", "tokenizer", "tokens", "tolerance", "tools",
    "torrent", "torrents", "tracker", "tracklist", "trades", "trading", "train", "trainer", "training", "traktor",
    "transitions", "travel", "trilogy", "trip", "truenas", "tryhackme", "tutorial", "tutorials", "twitch",
    "txt2img", "typeface", "types", "typography", "ubuntu", "udemy", "uhd", "unconfirmed", "university", "unraid",
    "unsorted", "updated", "upscaled", "users", "util", "utils", "uv", "v2", "v3", "vacation", "valorant",
    "various", "vat", "vault", "vibe", "vinyl", "visa", "vite", "vlog", "vm", "vms", "vocab", "vocabulary", "vol",
    "volume", "vpn", "vst", "vuln", "waifu", "wallet", "wallpaper", "wallpapers", "watchlist", "web", "webpack",
    "webrip", "webtoon", "wedding", "weights", "widget", "win64", "windsurf", "wip", "wojak", "wordlist",
    "wordlists", "work", "workout", "worksheet", "worksheets", "world", "worldbuilding", "worlds", "writeup",
    "writeups", "x264", "x265", "x64", "x86_64", "xcode", "xvideos", "xxx", "yify", "youtube", "yts", "yuzu",
    "zettelkasten",
};
static const char *const pt_cwords[187] = {
    "accuracy", "add", "again", "agent", "ai", "aimbot", "alias", "allocator", "analysis", "android", "animation",
    "api", "apk", "asdf", "assignment", "backport", "batch", "board", "buffer", "bug", "build", "bump", "button",
    "bypass", "challenge", "change", "changelog", "changes", "chapter", "cheat", "checkpoint", "chore", "ci",
    "claude", "cleanup", "collision", "commit", "component", "config", "contributors", "copilot", "crash", "css",
    "cursor", "cve", "dataset", "deadlock", "dependabot", "deploy", "deprecate", "docker", "docs", "done",
    "dotfiles", "draft", "driver", "endpoint", "enemy", "env", "epoch", "eval", "experiment", "exploit", "feat",
    "feature", "figure", "final", "finetune", "firmware", "fix", "fixes", "form", "frontend", "gameplay",
    "generated", "gpu", "gradle", "hack", "handle", "handoff", "helm", "homework", "hw", "i2c", "idk", "implement",
    "improve", "initial", "injector", "ios", "k8s", "kernel", "keybind", "lab", "layout", "leak", "level", "lol",
    "loss", "lr", "memory", "menu", "merge", "metrics", "milestone", "minor", "model", "more", "navbar",
    "navigation", "notebook", "nvim", "oops", "optimize", "overflow", "page", "paper", "payload", "perf",
    "permission", "physics", "pin", "pipeline", "plan", "player", "plot", "pls", "poc", "pointer", "prod",
    "project", "prompt", "pull", "pwm", "race", "refactor", "release", "remove", "report", "request", "responsive",
    "results", "revert", "review", "rollback", "route", "scene", "screen", "secrets", "section", "sensor",
    "session", "shader", "simd", "small", "solve", "spawn", "spi", "sprite", "staging", "stuff", "style",
    "submission", "support", "syscall", "tasks", "temp", "terraform", "test", "tests", "theme", "thesis", "tmp",
    "tokenizer", "train", "training", "typo", "uart", "ui", "undefined", "undetected", "update", "version", "wip",
    "work", "writeup", "zsh",
};
static const char *const pt_apps[306] = {
    "3ds max", "7-zip", "ableton live", "adobe acrobat", "adobe after effects", "adobe illustrator",
    "adobe indesign", "adobe lightroom", "adobe photoshop", "adobe premiere pro", "advanced ip scanner",
    "affinity designer", "affinity photo", "affinity publisher", "aimp", "anaconda", "android studio", "anki",
    "antigravity", "anydesk", "arduino ide", "arena chess", "aseprite", "asio4all", "audacity", "autocad",
    "autodesk fusion", "autodesk inventor", "autohotkey", "badlion client", "balenaetcher", "bambu studio",
    "battle.net", "binance", "bitcoin core", "bittorrent", "bitwig studio", "blender", "brave", "burp suite",
    "calibre", "canva", "capcut", "capture one", "cdisplayex", "cemu", "chatgpt", "cheat engine", "chessbase",
    "cinema 4d", "citra", "claude", "clion", "clip studio paint", "cmake", "codex", "comfyui", "coreldraw",
    "crunchyroll", "cubase", "curseforge", "cursor", "darktable", "davinci resolve", "dbpoweramp", "deepskystacker",
    "deluge", "desmume", "discord", "disney+", "docker desktop", "dolphin", "duckstation", "dungeondraft",
    "dxo photolab", "ea app", "electrum", "epic games launcher", "equalizer apo", "evernote", "exact audio copy",
    "excel", "exodus", "extreme injector", "figma", "filmora", "final draft", "firealpaca", "firefox", "fl studio",
    "focusrite", "foobar2000", "fooocus", "foundry virtual tabletop", "freecad", "fritz", "fritzing", "fusion 360",
    "gamemaker", "garmin express", "geforce experience", "ghidra", "gimp", "git", "github desktop", "glazewm",
    "gnucash", "godot", "gog galaxy", "goldencheetah", "google chrome", "grammarly", "guitar pro", "handbrake",
    "hashcat", "houdini", "huion", "hxd", "ida", "inkscape", "intellij", "internet download manager", "invokeai",
    "jdownloader", "jellyfin", "jetbrains", "joplin", "jupyter", "kdenlive", "kicad", "kindle", "kobo", "kodi",
    "komorebi", "kontakt", "krita", "ledger live", "libreoffice", "lively wallpaper", "lm studio", "logseq",
    "luminar", "lunar client", "mame", "marvelous designer", "matlab", "maya", "medibang", "mendeley", "metatrader",
    "mgba", "microsoft edge", "microsoft teams", "miktex", "minecraft", "minecraft launcher", "mixxx",
    "mod organizer", "modrinth", "mp3tag", "mpc-hc", "mpv", "mremoteng", "msi afterburner", "musescore", "musicbee",
    "native instruments", "neovim", "netflix", "nicehash", "ninjatrader", "nmap", "node.js", "notepad++", "notion",
    "nvidia broadcast", "obs studio", "obsidian", "ollama", "onenote", "opera", "orcaslicer", "origin", "outlook",
    "overwolf", "paint tool sai", "pcsx2", "phantom", "pixinsight", "platformio", "plex", "postman", "potplayer",
    "powerpoint", "powertoys", "ppsspp", "prime video", "prism launcher", "pro tools", "process hacker",
    "prusaslicer", "putty", "pycharm", "python", "qbittorrent", "qobuz", "quickbooks", "quicken", "r2modman",
    "rainmeter", "rawtherapee", "reaper", "rekordbox", "remote desktop", "retroarch", "revit", "rider",
    "riot client", "roon", "rpcs3", "rpg maker", "rstudio", "rufus", "ryujinx", "sage", "scid", "scrivener",
    "serato dj", "sharpcap", "shotcut", "siril", "sketchup", "slack", "solidworks", "soulseek", "spotify", "spss",
    "stability matrix", "steam", "stellarium", "stream deck", "streamlabs", "stremio", "studio one", "sublime text",
    "substance 3d painter", "sumatrapdf", "sysinternals", "tabletop simulator", "tailscale", "tally", "teamviewer",
    "telegram", "texstudio", "thinkorswim", "thunderstore", "tidal", "tiled", "tlauncher", "topaz photo ai",
    "trader workstation", "tradingview", "traktor", "translucenttb", "transmission", "trezor suite", "turbotax",
    "ubisoft connect", "ultimaker cura", "unity", "unity hub", "unreal engine", "utorrent", "veeam", "vegas pro",
    "ventoy", "virtualbox", "virtualdj", "visual studio", "visual studio code", "vlc media player",
    "vmware workstation", "vortex", "vtube studio", "wacom", "wallpaper engine", "webex", "webstorm", "wemod",
    "whatsapp", "windows terminal", "windsurf", "winrar", "winscp", "wireguard", "wireshark", "word", "wsl",
    "x64dbg", "xbox", "yuzu", "zbrush", "zed", "zoom", "zotero", "zwift",
};
static const char *const pt_app_names[306] = {
    "3DS Max", "7-Zip", "Ableton Live", "Adobe Acrobat", "Adobe After Effects", "Adobe Illustrator",
    "Adobe Indesign", "Adobe Lightroom", "Adobe Photoshop", "Adobe Premiere Pro", "Advanced IP Scanner",
    "Affinity Designer", "Affinity Photo", "Affinity Publisher", "AIMP", "Anaconda", "Android Studio", "Anki",
    "Antigravity", "AnyDesk", "Arduino IDE", "Arena Chess", "Aseprite", "ASIO4ALL", "Audacity", "AutoCAD",
    "Autodesk Fusion", "Autodesk Inventor", "AutoHotkey", "Badlion Client", "balenaEtcher", "Bambu Studio",
    "Battle.net", "Binance", "Bitcoin Core", "BitTorrent", "Bitwig Studio", "Blender", "Brave", "Burp Suite",
    "Calibre", "Canva", "CapCut", "Capture One", "CDisplayEx", "Cemu", "ChatGPT", "Cheat Engine", "ChessBase",
    "Cinema 4d", "Citra", "Claude", "CLion", "Clip Studio Paint", "CMake", "Codex", "ComfyUI", "CorelDRAW",
    "Crunchyroll", "Cubase", "CurseForge", "Cursor", "Darktable", "DaVinci Resolve", "dBpoweramp", "DeepSkyStacker",
    "Deluge", "DeSmuME", "Discord", "Disney+", "Docker Desktop", "Dolphin", "DuckStation", "Dungeondraft",
    "Dxo Photolab", "EA App", "Electrum", "Epic Games Launcher", "Equalizer APO", "Evernote", "Exact Audio Copy",
    "Excel", "Exodus", "Extreme Injector", "Figma", "Filmora", "Final Draft", "FireAlpaca", "Firefox", "FL Studio",
    "Focusrite", "foobar2000", "Fooocus", "Foundry Virtual Tabletop", "FreeCAD", "Fritz", "Fritzing", "Fusion 360",
    "GameMaker", "Garmin Express", "Geforce Experience", "Ghidra", "Gimp", "Git", "GitHub Desktop", "GlazeWM",
    "GnuCash", "Godot", "GOG Galaxy", "GoldenCheetah", "Google Chrome", "Grammarly", "Guitar Pro", "HandBrake",
    "Hashcat", "Houdini", "Huion", "HXD", "IDA", "Inkscape", "IntelliJ", "Internet Download Manager", "InvokeAI",
    "JDownloader", "Jellyfin", "JetBrains", "Joplin", "Jupyter", "Kdenlive", "KiCad", "Kindle", "Kobo", "Kodi",
    "Komorebi", "Kontakt", "Krita", "Ledger Live", "LibreOffice", "Lively Wallpaper", "LM Studio", "Logseq",
    "Luminar", "Lunar Client", "MAME", "Marvelous Designer", "MATLAB", "Maya", "MediBang", "Mendeley", "MetaTrader",
    "mGBA", "Microsoft Edge", "Microsoft Teams", "MiKTeX", "Minecraft", "Minecraft Launcher", "Mixxx",
    "Mod Organizer", "Modrinth", "Mp3tag", "MPC-HC", "MPV", "mRemoteNG", "MSI Afterburner", "MuseScore", "MusicBee",
    "Native Instruments", "Neovim", "Netflix", "NiceHash", "NinjaTrader", "Nmap", "Node.js", "Notepad++", "Notion",
    "Nvidia Broadcast", "OBS Studio", "Obsidian", "Ollama", "OneNote", "Opera", "OrcaSlicer", "Origin", "Outlook",
    "Overwolf", "Paint Tool Sai", "PCSX2", "Phantom", "PixInsight", "PlatformIO", "Plex", "Postman", "PotPlayer",
    "PowerPoint", "PowerToys", "PPSSPP", "Prime Video", "Prism Launcher", "Pro Tools", "Process Hacker",
    "PrusaSlicer", "PuTTY", "PyCharm", "Python", "qBittorrent", "Qobuz", "QuickBooks", "Quicken", "r2modman",
    "Rainmeter", "RawTherapee", "Reaper", "Rekordbox", "Remote Desktop", "RetroArch", "Revit", "Rider",
    "Riot Client", "Roon", "RPCS3", "RPG Maker", "RStudio", "Rufus", "Ryujinx", "Sage", "Scid", "Scrivener",
    "Serato DJ", "SharpCap", "Shotcut", "Siril", "SketchUp", "Slack", "SolidWorks", "Soulseek", "Spotify", "SPSS",
    "Stability Matrix", "Steam", "Stellarium", "Stream Deck", "Streamlabs", "Stremio", "Studio One", "Sublime Text",
    "Substance 3d Painter", "SumatraPDF", "Sysinternals", "Tabletop Simulator", "Tailscale", "Tally", "TeamViewer",
    "Telegram", "TeXstudio", "Thinkorswim", "Thunderstore", "Tidal", "Tiled", "TLauncher", "Topaz Photo AI",
    "Trader Workstation", "TradingView", "Traktor", "TranslucentTB", "Transmission", "Trezor Suite", "TurboTax",
    "Ubisoft Connect", "Ultimaker Cura", "Unity", "Unity Hub", "Unreal Engine", "uTorrent", "Veeam", "Vegas Pro",
    "Ventoy", "VirtualBox", "VirtualDJ", "Visual Studio", "Visual Studio Code", "VLC media player",
    "VMware Workstation", "Vortex", "Vtube Studio", "Wacom", "Wallpaper Engine", "Webex", "WebStorm", "WeMod",
    "WhatsApp", "Windows Terminal", "Windsurf", "WinRAR", "WinSCP", "WireGuard", "Wireshark", "Word", "WSL",
    "x64dbg", "Xbox", "Yuzu", "ZBrush", "Zed", "Zoom", "Zotero", "Zwift",
};
static const char *const pt_categories[6] = {
    "Code and technology", "Creative work", "Study and work", "Entertainment", "Habits", "Life",
};

static const short pt_w_programmer[] = { 35, 36, 82, 117, 149, 160, 167, 174, 221, 226, 273, 357, 358, 386, 387, 441, 475, 519, 734, 747, 782, 788, 827, 828, 850, 872, 884, 885, -1 };
static const short pt_a_programmer[] = { 16, 52, 54, 70, 103, 104, 120, 125, 167, 172, 191, 202, 203, 216, 244, 278, 279, 287, 290, 297, -1 };
static const short pt_w_prototyper[] = { 16, 17, 33, 35, 36, 47, 60, 82, 92, 117, 134, 147, 149, 160, 164, 167, 172, 174, 192, 199, 221, 226, 273, 309, 318, 352, 357, 358, 371, 386, 387, 428, 441, 457, 467, 475, 490, 519, 525, 531, 558, 573, 631, 632, 640, 652, 706, 734, 747, 782, 788, 796, 809, 819, 827, 828, 850, 872, 884, 885, 894, 897, 914, 921, -1 };
static const short pt_a_prototyper[] = { 16, 18, 46, 51, 52, 54, 55, 61, 70, 103, 104, 120, 125, 139, 167, 172, 178, 191, 202, 203, 216, 244, 278, 279, 287, 290, 291, 297, 302, -1 };
static const short pt_w_webdev[] = { 35, 36, 47, 60, 82, 117, 149, 160, 164, 167, 174, 199, 221, 226, 273, 309, 318, 357, 358, 371, 386, 387, 428, 441, 457, 475, 519, 525, 531, 573, 640, 652, 706, 734, 747, 782, 788, 796, 809, 819, 827, 828, 850, 872, 884, 885, 897, 914, -1 };
static const short pt_a_webdev[] = { 5, 6, 11, 13, 16, 41, 52, 54, 57, 70, 84, 103, 104, 119, 120, 125, 167, 172, 191, 202, 203, 216, 244, 278, 279, 287, 290, 297, -1 };
static const short pt_w_systems[] = { 22, 35, 36, 45, 82, 99, 117, 149, 160, 162, 167, 174, 221, 226, 238, 273, 295, 357, 358, 386, 387, 415, 440, 441, 450, 475, 519, 522, 579, 734, 747, 772, 782, 788, 815, 827, 828, 835, 850, 872, 884, 885, -1 };
static const short pt_a_systems[] = { 16, 39, 52, 54, 70, 101, 103, 104, 114, 117, 118, 120, 125, 167, 171, 172, 191, 199, 202, 203, 216, 244, 278, 279, 287, 290, 295, 297, 298, -1 };
static const short pt_w_gamedev[] = { 28, 35, 36, 66, 82, 87, 117, 149, 156, 160, 167, 174, 221, 226, 260, 273, 323, 354, 357, 358, 386, 387, 403, 437, 438, 441, 475, 488, 489, 497, 519, 595, 601, 619, 677, 678, 698, 699, 726, 727, 734, 735, 747, 755, 782, 786, 787, 788, 827, 828, 829, 830, 841, 842, 850, 872, 884, 885, 886, -1 };
static const short pt_a_gamedev[] = { 0, 8, 16, 22, 37, 49, 52, 53, 54, 70, 87, 98, 102, 103, 104, 107, 115, 116, 120, 125, 135, 144, 146, 147, 167, 172, 185, 191, 202, 203, 216, 220, 244, 245, 257, 269, 270, 271, 278, 279, 284, 287, 290, 297, 301, -1 };
static const short pt_w_mobiledev[] = { 13, 27, 35, 36, 82, 117, 149, 160, 167, 174, 221, 226, 273, 304, 316, 338, 357, 358, 386, 387, 400, 441, 475, 481, 519, 734, 747, 782, 788, 827, 828, 850, 872, 884, 885, 919, 939, -1 };
static const short pt_a_mobiledev[] = { 16, 52, 54, 70, 103, 104, 120, 125, 167, 172, 191, 202, 203, 216, 244, 278, 279, 287, 290, 297, -1 };
static const short pt_w_datasci[] = { 26, 35, 36, 82, 117, 148, 149, 160, 167, 174, 201, 202, 221, 226, 247, 273, 277, 289, 357, 358, 386, 387, 412, 441, 475, 519, 540, 541, 576, 604, 668, 686, 734, 747, 782, 788, 827, 828, 850, 872, 884, 885, -1 };
static const short pt_a_datasci[] = { 15, 16, 52, 54, 70, 103, 104, 120, 125, 127, 145, 148, 153, 167, 172, 182, 191, 202, 203, 216, 221, 236, 244, 253, 278, 279, 287, 290, 297, 304, -1 };
static const short pt_w_mltinker[] = { 26, 35, 36, 82, 117, 137, 138, 148, 149, 160, 167, 174, 201, 202, 217, 221, 226, 247, 252, 263, 271, 273, 277, 289, 293, 334, 357, 358, 386, 387, 389, 412, 441, 453, 475, 515, 516, 519, 540, 541, 576, 604, 668, 686, 734, 747, 782, 788, 827, 828, 847, 850, 857, 859, 872, 884, 885, 918, -1 };
static const short pt_a_mltinker[] = { 15, 16, 18, 46, 51, 52, 54, 55, 56, 61, 70, 92, 103, 104, 120, 122, 125, 127, 139, 145, 148, 153, 167, 172, 178, 182, 191, 202, 203, 216, 221, 236, 237, 244, 253, 259, 278, 279, 287, 290, 291, 297, 302, 304, -1 };
static const short pt_w_maintainer[] = { 35, 36, 82, 117, 128, 149, 160, 167, 169, 174, 221, 226, 273, 332, 357, 358, 386, 387, 441, 443, 475, 476, 519, 672, 673, 701, 734, 747, 782, 788, 827, 828, 850, 872, 884, 885, -1 };
static const short pt_a_maintainer[] = { 16, 52, 54, 70, 103, 104, 120, 125, 167, 172, 191, 202, 203, 216, 244, 278, 279, 287, 290, 297, -1 };
static const short pt_w_devops[] = { 31, 35, 36, 82, 117, 149, 160, 167, 174, 213, 214, 221, 225, 226, 273, 339, 356, 357, 358, 386, 387, 407, 411, 423, 441, 475, 519, 535, 598, 627, 630, 734, 747, 782, 788, 792, 826, 827, 828, 850, 872, 884, 885, -1 };
static const short pt_a_devops[] = { 10, 16, 19, 30, 52, 54, 70, 103, 104, 120, 125, 162, 167, 172, 191, 201, 202, 203, 213, 216, 222, 244, 247, 249, 251, 273, 275, 276, 278, 279, 281, 287, 290, 293, 294, 297, -1 };
static const short pt_w_scriptkiddie[] = { 18, 34, 57, 97, 120, 135, 136, 181, 182, 185, 186, 187, 205, 229, 232, 233, 315, 335, 350, 351, 390, 391, 392, 416, 429, 455, 554, 571, 614, 647, 650, 681, 732, 753, 785, 797, 858, 877, 890, 920, 937, -1 };
static const short pt_a_scriptkiddie[] = { 32, 35, 39, 47, 66, 75, 77, 83, 100, 101, 108, 114, 117, 118, 121, 123, 163, 171, 184, 199, 204, 217, 234, 238, 264, 267, 272, 288, 295, 298, 299, -1 };
static const short pt_w_hacker[] = { 35, 36, 82, 117, 119, 149, 160, 167, 174, 188, 194, 221, 226, 273, 278, 279, 357, 358, 377, 386, 387, 441, 475, 477, 499, 519, 539, 563, 587, 588, 592, 641, 659, 690, 702, 734, 747, 756, 782, 788, 827, 828, 850, 866, 872, 884, 885, 907, 924, 925, 933, 934, -1 };
static const short pt_a_hacker[] = { 16, 30, 39, 52, 54, 70, 101, 103, 104, 114, 117, 118, 120, 125, 167, 171, 172, 191, 199, 202, 203, 216, 222, 244, 249, 275, 276, 278, 279, 281, 287, 290, 294, 295, 297, 298, -1 };
static const short pt_w_sysadmin[] = { 54, 64, 65, 143, 215, 224, 294, 333, 373, 397, 460, 529, 585, 705, 748, 812, 883, 905, -1 };
static const short pt_a_sysadmin[] = { 3, 10, 19, 30, 81, 137, 152, 162, 179, 183, 193, 201, 213, 222, 232, 247, 249, 251, 273, 275, 276, 281, 286, 293, 294, 296, -1 };
static const short pt_w_hardware[] = { 41, 77, 102, 107, 189, 203, 257, 258, 266, 290, 327, 521, 544, 590, 624, 625, 626, 637, 649, 729, 741, 774, 800, 834, -1 };
static const short pt_a_hardware[] = { 16, 20, 25, 26, 27, 31, 52, 54, 70, 94, 96, 97, 103, 104, 120, 125, 129, 167, 172, 181, 189, 191, 200, 202, 203, 215, 216, 231, 233, 244, 268, 278, 279, 287, 290, 297, -1 };
static const short pt_w_ricer[] = { 1, 5, 61, 62, 125, 230, 234, 344, 378, 379, 527, 548, 611, 646, 696, 831, 832, 876, 910, 911, -1 };
static const short pt_a_ricer[] = { 16, 28, 52, 54, 70, 103, 104, 105, 120, 125, 133, 138, 167, 172, 191, 194, 202, 203, 209, 216, 244, 263, 278, 279, 285, 287, 290, 297, -1 };
static const short pt_w_homelabber[] = { 23, 31, 38, 206, 213, 214, 225, 288, 339, 356, 367, 369, 406, 407, 411, 413, 423, 451, 452, 482, 505, 524, 535, 538, 597, 598, 602, 627, 630, 635, 792, 826, 865, 874, 879, 899, 900, 938, -1 };
static const short pt_a_homelabber[] = { 10, 19, 30, 58, 69, 124, 132, 160, 161, 162, 168, 190, 192, 196, 201, 213, 222, 242, 247, 249, 251, 273, 275, 276, 280, 281, 293, 294, -1 };
static const short pt_w_distrohopper[] = { 23, 38, 125, 206, 230, 234, 288, 344, 378, 379, 413, 451, 452, 482, 505, 527, 538, 548, 611, 646, 696, 831, 832, 874, 938, -1 };
static const short pt_a_distrohopper[] = { 16, 28, 30, 52, 54, 70, 103, 104, 105, 120, 125, 133, 138, 167, 172, 191, 194, 202, 203, 209, 216, 222, 244, 249, 263, 275, 276, 278, 279, 281, 285, 287, 290, 294, 297, -1 };
static const short pt_w_artist[] = { 113, 114, 131, 158, 159, 165, 236, 285, 383, 448, 552, 574, 575, 664, 665, 667, 764, 765, 922, -1 };
static const short pt_a_artist[] = { 5, 6, 8, 11, 13, 41, 53, 57, 84, 87, 102, 116, 119, 135, 147, 185, 284, -1 };
static const short pt_w_designer[] = { 69, 91, 103, 104, 108, 109, 149, 150, 209, 268, 305, 306, 307, 380, 381, 401, 419, 445, 458, 459, 512, 513, 618, 644, 669, 688, 719, 745, 824, 825, 871, 873, -1 };
static const short pt_a_designer[] = { 5, 6, 8, 11, 13, 41, 53, 57, 84, 87, 102, 116, 119, 135, 147, 185, 284, -1 };
static const short pt_w_artist3d[] = { 28, 66, 87, 354, 488, 489, 497, 677, 678, 698, 699, 735, 829, 830, 886, -1 };
static const short pt_a_artist3d[] = { 0, 8, 37, 49, 53, 87, 102, 115, 116, 135, 144, 146, 147, 185, 245, 284, 301, -1 };
static const short pt_w_photographer[] = { 59, 85, 124, 142, 195, 248, 250, 280, 284, 341, 366, 418, 425, 446, 520, 536, 582, 616, 617, 623, 651, 730, 758, 778, 917, -1 };
static const short pt_a_photographer[] = { 7, 8, 12, 43, 53, 62, 74, 87, 102, 116, 135, 141, 147, 185, 210, 284, -1 };
static const short pt_w_videoeditor[] = { 111, 173, 204, 291, 292, 298, 308, 396, 426, 468, 469, 530, 567, 620, 636, 654, 693, 742, 843, 881, 887, 888, 898, -1 };
static const short pt_a_videoeditor[] = { 4, 8, 9, 42, 53, 63, 85, 87, 102, 113, 116, 128, 135, 147, 175, 176, 185, 229, 240, 241, 274, 283, 284, -1 };
static const short pt_w_creator[] = { 111, 129, 151, 204, 253, 308, 361, 396, 468, 469, 550, 567, 569, 570, 620, 636, 662, 663, 742, 759, 784, 806, 836, 837, 840, 843, 869, 898, 943, -1 };
static const short pt_a_creator[] = { 4, 8, 9, 32, 42, 53, 63, 75, 77, 85, 87, 100, 102, 108, 113, 116, 128, 135, 147, 163, 175, 176, 184, 185, 217, 229, 238, 240, 241, 267, 274, 283, 284, 299, -1 };
static const short pt_w_podcaster[] = { 53, 262, 346, 395, 606, 708, 760, -1 };
static const short pt_a_podcaster[] = { 2, 23, 24, 36, 59, 89, 90, 112, 134, 164, 166, 175, 176, 198, 211, 240, 241, 243, 283, -1 };
static const short pt_w_musician[] = { 68, 71, 141, 179, 211, 212, 240, 329, 347, 470, 596, 661, 670, 750, 776, 777, 816, 817, 820, -1 };
static const short pt_a_musician[] = { 2, 23, 24, 36, 59, 89, 90, 112, 134, 164, 166, 198, 211, 243, -1 };
static const short pt_w_beatmaker[] = { 9, 75, 76, 100, 101, 239, 362, 393, 417, 462, 463, 486, 509, 510, 675, 717, 718, 746, 770, 799, 906, -1 };
static const short pt_a_beatmaker[] = { 2, 23, 24, 36, 59, 89, 90, 112, 134, 164, 166, 198, 211, 243, -1 };
static const short pt_w_dj[] = { 9, 20, 21, 43, 75, 76, 98, 100, 101, 161, 183, 210, 219, 239, 287, 343, 362, 365, 393, 417, 462, 463, 485, 486, 509, 510, 511, 564, 671, 675, 717, 718, 743, 746, 751, 763, 770, 780, 799, 854, 860, 861, 891, 906, -1 };
static const short pt_a_dj[] = { 2, 23, 24, 36, 59, 89, 90, 112, 134, 156, 164, 166, 198, 211, 212, 227, 243, 262, 277, -1 };
static const short pt_w_audiophile[] = { 2, 4, 10, 20, 21, 43, 161, 210, 219, 241, 287, 299, 343, 364, 365, 466, 564, 674, 700, 716, 763, 780, 891, 895, -1 };
static const short pt_a_audiophile[] = { 14, 64, 78, 80, 91, 159, 165, 205, 218, 256, -1 };
static const short pt_w_writer[] = { 88, 130, 173, 235, 267, 291, 292, 298, 426, 483, 530, 543, 565, 603, 607, 608, 609, 654, 693, 694, 731, 733, 802, 803, 814, 881, 887, 888, 931, -1 };
static const short pt_a_writer[] = { 3, 17, 79, 81, 86, 111, 126, 137, 140, 152, 174, 177, 179, 183, 193, 226, 232, 286, 296, -1 };
static const short pt_w_fontcollector[] = { 69, 91, 103, 104, 109, 305, 306, 307, 380, 381, 401, 419, 445, 458, 459, 512, 513, 618, 669, 719, 745, 824, 825, 871, 873, -1 };
static const short pt_a_fontcollector[] = { 5, 6, 11, 13, 41, 57, 84, 119, -1 };
static const short pt_w_maker[] = { 41, 46, 56, 77, 102, 107, 189, 203, 237, 251, 257, 258, 266, 290, 303, 327, 521, 544, 580, 581, 590, 600, 624, 625, 626, 637, 649, 695, 729, 738, 741, 774, 775, 800, 834, 849, -1 };
static const short pt_a_maker[] = { 0, 20, 25, 26, 27, 31, 37, 49, 94, 96, 97, 115, 129, 144, 146, 181, 189, 200, 215, 231, 233, 245, 268, 301, -1 };
static const short pt_w_cadengineer[] = { 15, 46, 56, 207, 237, 251, 303, 375, 422, 492, 495, 506, 556, 580, 581, 600, 610, 622, 642, 682, 695, 728, 738, 775, 793, 844, 849, -1 };
static const short pt_a_cadengineer[] = { 3, 25, 26, 27, 81, 94, 97, 129, 137, 152, 179, 183, 193, 215, 231, 232, 233, 286, 296, -1 };
static const short pt_w_genartist[] = { 58, 137, 138, 157, 170, 217, 252, 263, 271, 293, 334, 384, 389, 453, 464, 465, 500, 515, 516, 566, 736, 789, 847, 857, 859, 870, 882, 918, -1 };
static const short pt_a_genartist[] = { 8, 18, 46, 51, 53, 55, 56, 61, 87, 92, 102, 116, 122, 135, 139, 147, 178, 185, 237, 259, 284, 291, 302, -1 };
static const short pt_w_student[] = { 48, 49, 96, 146, 155, 175, 176, 177, 178, 272, 274, 370, 424, 431, 432, 487, 501, 519, 643, 740, 813, 867, 868, 875, 878, 928, -1 };
static const short pt_a_student[] = { 3, 15, 17, 79, 81, 126, 127, 137, 140, 145, 148, 152, 153, 174, 177, 179, 182, 183, 193, 221, 232, 236, 253, 286, 296, 304, -1 };
static const short pt_w_researcher[] = { 11, 26, 44, 79, 144, 145, 148, 166, 201, 202, 220, 247, 277, 289, 342, 409, 412, 540, 541, 576, 577, 578, 604, 634, 668, 686, 691, 692, 811, 833, -1 };
static const short pt_a_researcher[] = { 3, 15, 17, 79, 81, 126, 127, 137, 140, 145, 148, 152, 153, 174, 177, 179, 182, 183, 193, 221, 232, 236, 253, 286, 296, 304, -1 };
static const short pt_w_teacher[] = { 32, 48, 49, 52, 146, 155, 178, 190, 272, 274, 336, 337, 370, 424, 431, 432, 434, 435, 501, 643, 709, 740, 807, 813, 878, 928, 929, -1 };
static const short pt_a_teacher[] = { 3, 17, 79, 81, 126, 137, 140, 152, 174, 177, 179, 183, 193, 232, 286, 296, -1 };
static const short pt_w_office[] = { 15, 207, 375, 422, 492, 495, 506, 556, 610, 622, 642, 682, 728, 793, 844, -1 };
static const short pt_a_office[] = { 3, 81, 137, 152, 179, 183, 193, 232, 286, 296, -1 };
static const short pt_w_accountant[] = { 67, 116, 275, 276, 296, 310, 345, 398, 399, 433, 473, 589, 599, 655, 656, 660, 794, 795, 821, 822, 853, 892, -1 };
static const short pt_a_accountant[] = { 3, 81, 106, 137, 152, 179, 183, 193, 206, 207, 224, 232, 250, 266, 286, 296, -1 };
static const short pt_w_sheetwizard[] = { 15, 116, 207, 310, 375, 422, 473, 492, 495, 506, 556, 599, 610, 622, 642, 682, 728, 793, 844, 853, -1 };
static const short pt_a_sheetwizard[] = { 3, 81, 137, 152, 179, 183, 193, 232, 286, 296, -1 };
static const short pt_w_paperwork[] = { 37, 67, 80, 81, 127, 168, 275, 276, 296, 313, 314, 345, 394, 398, 399, 430, 433, 436, 584, 589, 655, 656, 660, 723, 725, 761, 794, 795, 821, 822, 892, -1 };
static const short pt_a_paperwork[] = { 3, 40, 44, 81, 130, 131, 137, 152, 179, 183, 193, 232, 246, 286, 296, -1 };
static const short pt_w_jobhunter[] = { 173, 193, 291, 292, 298, 426, 449, 530, 553, 615, 654, 666, 687, 693, 881, 887, 888, -1 };
static const short pt_a_jobhunter[] = { 3, 81, 137, 152, 179, 183, 193, 232, 286, 296, -1 };
static const short pt_w_freelancer[] = { 67, 69, 103, 104, 108, 109, 149, 150, 209, 268, 275, 276, 296, 305, 345, 380, 381, 398, 399, 419, 433, 458, 459, 512, 513, 589, 618, 644, 655, 656, 660, 688, 794, 795, 821, 822, 824, 825, 873, 892, -1 };
static const short pt_a_freelancer[] = { 3, 5, 6, 11, 13, 41, 57, 81, 84, 119, 137, 152, 179, 183, 193, 232, 286, 296, -1 };
static const short pt_w_bookworm[] = { 55, 93, 95, 122, 249, 264, 442, 744, 863, 904, -1 };
static const short pt_a_bookworm[] = { 40, 44, 130, 131, 246, -1 };
static const short pt_w_mangareader[] = { 24, 29, 72, 74, 231, 243, 265, 372, 410, 479, 480, 549, 568, 724, 810, 903, 908, 916, -1 };
static const short pt_a_mangareader[] = { 40, 44, 58, 69, 124, 130, 131, 132, 160, 161, 168, 190, 192, 196, 242, 246, 280, -1 };
static const short pt_w_notetaker[] = { 196, 216, 382, 385, 409, 542, 551, 845, 893, 946, -1 };
static const short pt_a_notetaker[] = { 17, 79, 126, 140, 174, 177, -1 };
static const short pt_w_languagelearner[] = { 30, 246, 300, 317, 328, 340, 363, 376, 404, 408, 414, 421, 781, 901, 902, -1 };
static const short pt_a_languagelearner[] = { 17, 58, 69, 79, 124, 126, 132, 140, 160, 161, 168, 174, 177, 190, 192, 196, 242, 280, -1 };
static const short pt_w_coursecollector[] = { 35, 36, 82, 96, 117, 149, 160, 167, 174, 175, 176, 177, 221, 226, 273, 357, 358, 386, 387, 441, 475, 487, 519, 734, 747, 782, 788, 827, 828, 850, 867, 868, 872, 875, 884, 885, -1 };
static const short pt_a_coursecollector[] = { 35, 58, 66, 69, 121, 123, 124, 132, 160, 161, 168, 190, 192, 196, 204, 234, 242, 264, 272, 280, -1 };
static const short pt_w_bingewatcher[] = { 8, 25, 163, 349, 355, 528, 713, 714, 715, 737, 913, 915, 935, -1 };
static const short pt_a_bingewatcher[] = { 35, 58, 66, 69, 121, 123, 124, 132, 160, 161, 168, 190, 192, 196, 204, 234, 242, 264, 272, 280, -1 };
static const short pt_w_moviecollector[] = { 0, 3, 6, 51, 89, 112, 242, 281, 353, 360, 648, 676, 936, 942, 944, -1 };
static const short pt_a_moviecollector[] = { 30, 35, 58, 66, 69, 121, 123, 124, 132, 160, 161, 168, 190, 192, 196, 204, 222, 234, 242, 249, 264, 272, 275, 276, 280, 281, 294, -1 };
static const short pt_w_animefan[] = { 8, 24, 25, 29, 72, 74, 163, 231, 243, 265, 349, 355, 372, 410, 479, 480, 528, 549, 568, 713, 714, 715, 724, 737, 810, 903, 908, 913, 915, 916, 935, -1 };
static const short pt_a_animefan[] = { 35, 58, 66, 69, 121, 123, 124, 132, 160, 161, 168, 190, 192, 196, 204, 234, 242, 264, 272, 280, -1 };
static const short pt_w_gamer[] = { 34, 57, 185, 186, 187, 229, 261, 315, 321, 324, 330, 427, 429, 571, 647, 681, 721, 722, 732, 752, 798, 890, -1 };
static const short pt_a_gamer[] = { 32, 75, 77, 100, 108, 163, 175, 176, 184, 217, 238, 240, 241, 267, 283, 299, -1 };
static const short pt_w_competitive[] = { 34, 57, 129, 151, 185, 186, 187, 229, 253, 261, 315, 321, 324, 330, 361, 427, 429, 550, 569, 570, 571, 647, 662, 663, 681, 721, 722, 732, 752, 759, 784, 798, 806, 836, 837, 840, 869, 890, 943, -1 };
static const short pt_a_competitive[] = { 32, 75, 77, 100, 108, 163, 175, 176, 184, 217, 238, 240, 241, 267, 283, 299, -1 };
static const short pt_w_modder[] = { 256, 261, 282, 283, 312, 321, 324, 330, 427, 456, 514, 517, 518, 532, 561, 572, 605, 683, 721, 722, 752, 762, 769, 798, -1 };
static const short pt_a_modder[] = { 32, 47, 60, 75, 77, 83, 100, 108, 157, 158, 163, 184, 197, 208, 217, 238, 255, 267, 282, 288, 299, -1 };
static const short pt_w_emulator[] = { 84, 126, 228, 254, 255, 322, 326, 478, 523, 537, 591, 638, 639, 689, 703, 704, 712, 771, 812, 945, -1 };
static const short pt_a_emulator[] = { 32, 45, 50, 67, 71, 72, 75, 77, 100, 108, 143, 150, 163, 184, 186, 195, 214, 217, 219, 223, 238, 267, 299, 300, -1 };
static const short pt_w_minecrafter[] = { 118, 200, 256, 282, 283, 312, 456, 502, 514, 517, 518, 532, 561, 572, 605, 683, 684, 754, 762, 767, 768, 769, 783, 930, 932, -1 };
static const short pt_a_minecrafter[] = { 29, 32, 60, 75, 77, 100, 108, 142, 154, 155, 157, 158, 163, 184, 197, 208, 217, 238, 255, 258, 267, 282, 299, -1 };
static const short pt_w_musiccollector[] = { 20, 21, 43, 161, 210, 219, 287, 343, 365, 564, 763, 780, 891, -1 };
static const short pt_a_musiccollector[] = { 14, 35, 58, 64, 66, 69, 78, 80, 91, 121, 123, 124, 132, 159, 160, 161, 165, 168, 190, 192, 196, 204, 205, 218, 234, 242, 256, 264, 272, 280, -1 };
static const short pt_w_memecollector[] = { 70, 184, 191, 197, 319, 454, 461, 493, 494, 593, 653, 757, 923, -1 };
static const short pt_a_memecollector[] = { -1 };
static const short pt_w_gooner[] = { 105, 286, 331, 359, 405, 439, 545, 546, 547, 557, 612, 613, 645, 710, 940, 941, -1 };
static const short pt_a_gooner[] = { 35, 58, 66, 69, 121, 123, 124, 132, 160, 161, 168, 190, 192, 196, 204, 234, 242, 264, 272, 280, -1 };
static const short pt_w_pirate[] = { 0, 3, 6, 12, 51, 89, 112, 152, 180, 227, 232, 233, 242, 281, 297, 353, 360, 391, 392, 420, 533, 554, 614, 633, 648, 676, 679, 726, 753, 766, 851, 852, 877, 920, 936, 937, 942, 944, -1 };
static const short pt_a_pirate[] = { 35, 47, 58, 66, 69, 83, 121, 123, 124, 132, 160, 161, 168, 190, 192, 196, 204, 234, 242, 264, 272, 280, 288, -1 };
static const short pt_w_tabletop[] = { 7, 73, 123, 223, 245, 368, 586, 749, 848, -1 };
static const short pt_a_tabletop[] = { 17, 73, 79, 93, 126, 140, 174, 177, 248, -1 };
static const short pt_w_chessplayer[] = { 139, 259, 444, 559, 560, 680, 818, -1 };
static const short pt_a_chessplayer[] = { 21, 48, 95, 225, -1 };
static const short pt_w_wallpapercollector[] = { 1, 5, 61, 62, 876, 910, 911, -1 };
static const short pt_a_wallpapercollector[] = { 28, 105, 133, 138, 194, 209, 263, 285, -1 };
static const short pt_w_datahoarder[] = { 39, 40, 154, 232, 233, 244, 391, 392, 507, 508, 554, 555, 614, 753, 779, 808, 877, 880, 920, 937, -1 };
static const short pt_a_datahoarder[] = { 30, 35, 58, 66, 69, 121, 123, 124, 132, 160, 161, 168, 190, 192, 196, 204, 222, 234, 242, 249, 264, 272, 275, 276, 280, 281, 294, -1 };
static const short pt_w_downloadhoarder[] = { 173, 232, 233, 291, 292, 298, 391, 392, 426, 530, 554, 614, 654, 693, 753, 877, 881, 887, 888, 920, 937, -1 };
static const short pt_a_downloadhoarder[] = { -1 };
static const short pt_w_screenshothoarder[] = { -1 };
static const short pt_a_screenshothoarder[] = { -1 };
static const short pt_w_desktopdumper[] = { 173, 291, 292, 298, 426, 530, 654, 693, 881, 887, 888, -1 };
static const short pt_a_desktopdumper[] = { -1 };
static const short pt_w_dupkeeper[] = { 173, 291, 292, 298, 426, 530, 654, 693, 881, 887, 888, -1 };
static const short pt_a_dupkeeper[] = { -1 };
static const short pt_w_neatfreak[] = { 14, 42, 594, 629, 685, 926, -1 };
static const short pt_a_neatfreak[] = { -1 };
static const short pt_w_archivist[] = { 39, 40, 54, 64, 65, 143, 154, 215, 224, 244, 294, 333, 373, 397, 460, 507, 508, 529, 555, 585, 705, 748, 779, 808, 812, 880, 883, 905, -1 };
static const short pt_a_archivist[] = { 30, 222, 249, 275, 276, 281, 294, -1 };
static const short pt_w_installercollector[] = { 12, 152, 180, 227, 232, 233, 297, 391, 392, 420, 533, 554, 614, 633, 679, 726, 753, 766, 851, 852, 877, 920, 937, -1 };
static const short pt_a_installercollector[] = { -1 };
static const short pt_w_minimalist[] = { -1 };
static const short pt_a_minimalist[] = { -1 };
static const short pt_w_newhere[] = { -1 };
static const short pt_a_newhere[] = { -1 };
static const short pt_w_casual[] = { -1 };
static const short pt_a_casual[] = { 3, 58, 69, 81, 124, 132, 137, 152, 160, 161, 168, 179, 183, 190, 192, 193, 196, 232, 242, 280, 286, 296, -1 };
static const short pt_w_cryptobro[] = { 19, 63, 70, 83, 86, 110, 115, 132, 133, 153, 184, 191, 197, 208, 222, 269, 270, 311, 319, 388, 433, 454, 461, 493, 494, 498, 503, 504, 534, 562, 593, 621, 653, 739, 757, 773, 801, 804, 846, 855, 856, 909, 912, 923, -1 };
static const short pt_a_cryptobro[] = { 33, 34, 76, 82, 136, 149, 169, 170, 187, 254, 260, 261, 265, -1 };
static const short pt_w_trader[] = { 63, 110, 116, 132, 133, 222, 310, 311, 388, 473, 562, 599, 801, 804, 853, 855, 856, 912, -1 };
static const short pt_a_trader[] = { 3, 33, 34, 76, 81, 82, 136, 137, 149, 152, 169, 170, 179, 183, 187, 193, 232, 254, 260, 261, 265, 286, 296, -1 };
static const short pt_w_traveler[] = { 90, 94, 124, 248, 250, 280, 302, 374, 402, 425, 446, 536, 583, 616, 617, 623, 651, 758, 778, 838, 839, 862, 864, 889, 896, -1 };
static const short pt_a_traveler[] = { 7, 12, 43, 62, 74, 141, 210, -1 };
static const short pt_w_athlete[] = { 325, 348, 474, 484, 491, 628, 697, 707, 711, 805, 927, -1 };
static const short pt_a_athlete[] = { 99, 109, 305, -1 };
static const short pt_w_familyarchivist[] = { 59, 85, 90, 94, 142, 195, 284, 302, 341, 366, 374, 402, 418, 520, 582, 583, 730, 838, 839, 862, 864, 889, 896, 917, -1 };
static const short pt_a_familyarchivist[] = { -1 };
static const short pt_w_homecook[] = { 106, 121, 140, 171, 218, 496, 657, 658, 720, -1 };
static const short pt_a_homecook[] = { -1 };
static const short pt_w_stargazer[] = { 50, 78, 198, 301, 320, 447, 471, 472, 526, 790, 791, 823, -1 };
static const short pt_a_stargazer[] = { 7, 12, 43, 62, 65, 74, 141, 188, 210, 228, 230, 239, -1 };

typedef struct PtTitle {
    const char *id, *name, *blurb;
    int category;            /* an index of pt_categories */
    bool rude;               /* hidden when the setting for rude titles is off */
    short groups[6];         /* the file groups that are evidence for the title, -1 at the end */
    short scalars[4];        /* the scalars that are evidence for the title, -1 at the end */
    const short *words;      /* the name words of the title, -1 at the end */
    const short *apps;       /* the programs of the title, -1 at the end */
} PtTitle;
static const PtTitle pt_titles[80] = {
    { "programmer", "Programmer", "You write code, and you write it yourself.", 0, false, { PG_c_cpp, PG_python, PG_js_ts, PG_java, PG_csharp, PG_config }, { PS_projects, PS_codedays, -1, -1 }, pt_w_programmer, pt_a_programmer },
    { "prototyper", "Prototyper", "A new app every week, and most of its code comes from a tool.", 0, false, { PG_ai_agent, PG_js_ts, PG_python, PG_web, PG_config, PG_markdown }, { PS_projects, PS_codedays, PS_ai, PS_conv }, pt_w_prototyper, pt_a_prototyper },
    { "webdev", "Web developer", "Components, pages and one more JavaScript framework.", 0, false, { PG_js_ts, PG_web, PG_config, PG_lock, PG_dep_dir, PG_build_meta }, { PS_projects, PS_codedays, -1, -1 }, pt_w_webdev, pt_a_webdev },
    { "systems", "Systems programmer", "Pointers, allocators and build files. You like the metal.", 0, false, { PG_c_cpp, PG_rust, PG_lowlevel, PG_binary, PG_build_meta, PG_shell }, { PS_projects, PS_codedays, -1, -1 }, pt_w_systems, pt_a_systems },
    { "gamedev", "Game developer", "You make games. Some of them are complete.", 0, false, { PG_game_install, PG_gameengine, PG_csharp, PG_c_cpp, PG_shader, PG_png }, { PS_projects, PS_codedays, -1, -1 }, pt_w_gamedev, pt_a_gamedev },
    { "mobiledev", "Mobile developer", "Apps for phones, and many build tools.", 0, false, { PG_mobile, PG_java, PG_js_ts, PG_config, PG_png, PG_build_meta }, { PS_projects, PS_codedays, -1, -1 }, pt_w_mobiledev, pt_a_mobiledev },
    { "datasci", "Data scientist", "Notebooks, CSV files and a plot for each question.", 0, false, { PG_notebook, PG_dataset, PG_python, PG_stats, PG_sql, PG_sheet }, { PS_projects, PS_codedays, -1, -1 }, pt_w_datasci, pt_a_datasci },
    { "mltinker", "ML tinkerer", "Checkpoints, GPUs and models that are larger than your games.", 0, false, { PG_model, PG_python, PG_notebook, PG_dataset, PG_config, PG_shell }, { PS_projects, PS_codedays, -1, -1 }, pt_w_mltinker, pt_a_mltinker },
    { "maintainer", "Open source maintainer", "You merge pull requests and write release notes.", 0, false, { PG_oss_meta, PG_build_meta, PG_markdown, PG_c_cpp, PG_python, PG_rust }, { PS_projects, PS_codedays, PS_conv, -1 }, pt_w_maintainer, pt_a_maintainer },
    { "devops", "DevOps engineer", "YAML is your programming language.", 0, false, { PG_infra, PG_config, PG_shell, PG_go, PG_python, PG_key }, { PS_projects, PS_codedays, PS_conv, -1 }, pt_w_devops, pt_a_devops },
    { "scriptkiddie", "Script kiddie", "You download tools that other persons wrote.", 0, true, { PG_game_install, PG_exe, PG_archive, PG_python, PG_shell, PG_text }, { PS_projects, PS_codedays, PS_lazy, PS_night }, pt_w_scriptkiddie, pt_a_scriptkiddie },
    { "hacker", "Hacker", "Captures, word lists and write-ups. You do security work.", 0, false, { PG_security, PG_python, PG_shell, PG_text, PG_c_cpp, PG_key }, { PS_projects, PS_codedays, PS_night, -1 }, pt_w_hacker, pt_a_hacker },
    { "sysadmin", "Sysadmin", "Scripts, logs and backups. You keep the machines alive.", 0, false, { PG_shell, PG_log, PG_config, PG_key, PG_backup, PG_diskimage }, { PS_projects, PS_codedays, -1, -1 }, pt_w_sysadmin, pt_a_sysadmin },
    { "hardware", "Hardware tinkerer", "Sketches for boards, and a soldering iron near the keyboard.", 0, false, { PG_electronics, PG_c_cpp, PG_print3d, PG_pdf, PG_python, PG_cad }, { PS_projects, PS_codedays, -1, -1 }, pt_w_hardware, pt_a_hardware },
    { "ricer", "Ricer", "Your desktop looks better than your code.", 0, false, { PG_dotfile, PG_config, PG_shell, PG_lua, PG_png, PG_photo }, { PS_projects, PS_codedays, -1, -1 }, pt_w_ricer, pt_a_ricer },
    { "homelabber", "Homelabber", "A server in the cupboard, and services for a family of four hundred.", 0, false, { PG_diskimage, PG_infra, PG_config, PG_shell, PG_backup, PG_key }, { PS_projects, PS_codedays, -1, -1 }, pt_w_homelabber, pt_a_homelabber },
    { "distrohopper", "Distro hopper", "A new Linux each month. Windows stays for the games.", 0, false, { PG_diskimage, PG_shell, PG_dotfile, PG_config, PG_torrent, PG_text }, { PS_projects, PS_codedays, -1, -1 }, pt_w_distrohopper, pt_a_distrohopper },
    { "artist", "Artist", "Layers, brushes and a folder of references.", 1, false, { PG_artproj, PG_png, PG_photo, PG_memeimg, PG_pdf, PG_vector }, { -1, -1, -1, -1 }, pt_w_artist, pt_a_artist },
    { "designer", "Graphic designer", "Logos, mock-ups and 400 fonts.", 1, false, { PG_vector, PG_artproj, PG_font, PG_pdf, PG_png, PG_photo }, { -1, -1, -1, -1 }, pt_w_designer, pt_a_designer },
    { "artist3d", "3D artist", "Models, textures and renders that take all night.", 1, false, { PG_model3d, PG_png, PG_photo, PG_artproj, PG_video, PG_print3d }, { -1, -1, -1, -1 }, pt_w_artist3d, pt_a_artist3d },
    { "photographer", "Photographer", "RAW files by the thousand, and one good picture in each hundred.", 1, false, { PG_rawphoto, PG_photo, PG_camera, PG_artproj, PG_video, -1 }, { -1, -1, -1, -1 }, pt_w_photographer, pt_a_photographer },
    { "videoeditor", "Video editor", "Footage, projects, and exports named final_v7.", 1, false, { PG_videoproj, PG_video, PG_wav, PG_audio, PG_png, PG_photo }, { -1, -1, -1, -1 }, pt_w_videoeditor, pt_a_videoeditor },
    { "creator", "Content creator", "Thumbnails, overlays and clips for the channel.", 1, false, { PG_video, PG_png, PG_videoproj, PG_artproj, PG_audio, PG_wav }, { -1, -1, -1, -1 }, pt_w_creator, pt_a_creator },
    { "podcaster", "Podcaster", "Episodes, guests and long recordings of persons who talk.", 1, false, { PG_wav, PG_audio, PG_daw, PG_text, PG_worddoc, PG_png }, { -1, -1, -1, -1 }, pt_w_podcaster, pt_a_podcaster },
    { "musician", "Musician", "Tabs, scores and recordings of take 14.", 1, false, { PG_sheetmusic, PG_pdf, PG_audio, PG_wav, PG_synth, PG_daw }, { -1, -1, -1, -1 }, pt_w_musician, pt_a_musician },
    { "beatmaker", "Beat maker", "Projects, sample packs and 3,000 kick drums.", 1, false, { PG_daw, PG_wav, PG_synth, PG_audio, PG_lossless, -1 }, { -1, -1, -1, -1 }, pt_w_beatmaker, pt_a_beatmaker },
    { "dj", "DJ", "Crates, sets and a library sorted by BPM.", 1, false, { PG_audio, PG_lossless, PG_wav, PG_playlist, PG_video, -1 }, { -1, -1, -1, -1 }, pt_w_dj, pt_a_dj },
    { "audiophile", "Audiophile", "Lossless files only. You can hear the difference.", 1, false, { PG_lossless, PG_playlist, PG_audio, PG_photo, PG_log, PG_text }, { -1, -1, -1, -1 }, pt_w_audiophile, pt_a_audiophile },
    { "writer", "Writer", "Drafts, chapters and a novel that is nearly complete.", 1, false, { PG_worddoc, PG_writing, PG_text, PG_markdown, PG_pdf, PG_ebook }, { -1, -1, -1, -1 }, pt_w_writer, pt_a_writer },
    { "fontcollector", "Font collector", "One more typeface cannot hurt.", 1, false, { PG_font, PG_archive, PG_vector, PG_pdf, -1, -1 }, { -1, -1, -1, -1 }, pt_w_fontcollector, pt_a_fontcollector },
    { "maker", "Maker", "The printer runs now. The models wait in the queue.", 1, false, { PG_print3d, PG_cad, PG_model3d, PG_photo, PG_electronics, PG_archive }, { -1, -1, -1, -1 }, pt_w_maker, pt_a_maker },
    { "cadengineer", "CAD engineer", "Assemblies, drawings and tolerances.", 1, false, { PG_cad, PG_pdf, PG_sheet, PG_model3d, PG_print3d, PG_worddoc }, { -1, -1, -1, -1 }, pt_w_cadengineer, pt_a_cadengineer },
    { "genartist", "Generative artist", "Thousands of generated pictures, and the models that made them.", 1, false, { PG_png, PG_model, PG_config, PG_memeimg, PG_photo, PG_text }, { -1, -1, -1, -1 }, pt_w_genartist, pt_a_genartist },
    { "student", "Student", "Lectures, homework and a deadline at midnight.", 2, false, { PG_pdf, PG_slides, PG_worddoc, PG_sheet, PG_text, PG_anki }, { PS_projects, PS_codedays, PS_lazy, PS_night }, pt_w_student, pt_a_student },
    { "researcher", "Researcher", "Papers to read, papers to write and reviewer 2.", 2, false, { PG_pdf, PG_latex, PG_dataset, PG_stats, PG_slides, PG_worddoc }, { PS_projects, PS_codedays, -1, -1 }, pt_w_researcher, pt_a_researcher },
    { "teacher", "Teacher", "Lesson plans, worksheets and a grade book.", 2, false, { PG_slides, PG_worddoc, PG_pdf, PG_sheet, PG_photo, PG_video }, { -1, -1, -1, -1 }, pt_w_teacher, pt_a_teacher },
    { "office", "Office worker", "Reports, decks and minutes of the meeting.", 2, false, { PG_worddoc, PG_sheet, PG_slides, PG_pdf, PG_email, PG_shortcut }, { -1, -1, -1, -1 }, pt_w_office, pt_a_office },
    { "accountant", "Accountant", "Invoices, ledgers and tax years.", 2, false, { PG_sheet, PG_pdf, PG_finance, PG_worddoc, PG_dataset, PG_email }, { -1, -1, -1, -1 }, pt_w_accountant, pt_a_accountant },
    { "sheetwizard", "Spreadsheet wizard", "Each problem is a spreadsheet problem.", 2, false, { PG_sheet, PG_dataset, PG_pdf, PG_worddoc, PG_slides, -1 }, { -1, -1, -1, -1 }, pt_w_sheetwizard, pt_a_sheetwizard },
    { "paperwork", "Paperwork warrior", "Scans, forms and a copy of each bill.", 2, false, { PG_pdf, PG_photo, PG_worddoc, PG_sheet, -1, -1 }, { -1, -1, -1, -1 }, pt_w_paperwork, pt_a_paperwork },
    { "jobhunter", "Job hunter", "Twelve versions of one resume.", 2, false, { PG_worddoc, PG_pdf, PG_dup, -1, -1, -1 }, { -1, -1, -1, -1 }, pt_w_jobhunter, pt_a_jobhunter },
    { "freelancer", "Freelancer", "A folder for each client, and an invoice in each folder.", 2, false, { PG_pdf, PG_worddoc, PG_sheet, PG_archive, PG_vector, PG_artproj }, { -1, -1, -1, -1 }, pt_w_freelancer, pt_a_freelancer },
    { "bookworm", "Bookworm", "More books than you can read in one life.", 2, false, { PG_ebook, PG_pdf, PG_comic, PG_audio, -1, -1 }, { -1, -1, -1, -1 }, pt_w_bookworm, pt_a_bookworm },
    { "mangareader", "Manga reader", "Volumes and chapters, in the correct order.", 2, false, { PG_comic, PG_photo, PG_png, PG_ebook, PG_archive, -1 }, { -1, -1, -1, -1 }, pt_w_mangareader, pt_a_mangareader },
    { "notetaker", "Note taker", "A second brain in Markdown.", 2, false, { PG_markdown, PG_text, PG_png, PG_pdf, PG_config, -1 }, { -1, -1, -1, -1 }, pt_w_notetaker, pt_a_notetaker },
    { "languagelearner", "Language learner", "Decks, grammar tables and a streak to protect.", 2, false, { PG_anki, PG_pdf, PG_audio, PG_text, PG_ebook, PG_subtitle }, { -1, -1, -1, -1 }, pt_w_languagelearner, pt_a_languagelearner },
    { "coursecollector", "Course collector", "You bought the course. You will watch it one day.", 2, false, { PG_video, PG_pdf, PG_subtitle, PG_archive, PG_text, PG_slides }, { -1, -1, -1, -1 }, pt_w_coursecollector, pt_a_coursecollector },
    { "bingewatcher", "Binge watcher", "One more episode, five times.", 3, false, { PG_video, PG_episode, PG_subtitle, -1, -1, -1 }, { PS_watched, -1, -1, -1 }, pt_w_bingewatcher, pt_a_bingewatcher },
    { "moviecollector", "Movie collector", "A film library with the correct posters.", 3, false, { PG_video, PG_subtitle, PG_photo, PG_text, -1, -1 }, { PS_watched, -1, -1, -1 }, pt_w_moviecollector, pt_a_moviecollector },
    { "animefan", "Anime fan", "Subs, not dubs. The watch list has 300 entries.", 3, false, { PG_video, PG_episode, PG_subtitle, PG_photo, PG_png, PG_memeimg }, { PS_watched, -1, -1, -1 }, pt_w_animefan, pt_a_animefan },
    { "gamer", "Gamer", "The library has 200 games. You play three of them.", 3, false, { PG_game_install, PG_gamesave, PG_screenshot, PG_video, PG_config, PG_shortcut }, { -1, -1, -1, -1 }, pt_w_gamer, pt_a_gamer },
    { "competitive", "Competitive gamer", "Configs, crosshairs and replays to study.", 3, false, { PG_gamesave, PG_config, PG_video, PG_game_install, PG_screenshot, -1 }, { -1, -1, -1, -1 }, pt_w_competitive, pt_a_competitive },
    { "modder", "Modder", "The game has 400 mods and starts one time in three.", 3, false, { PG_mod, PG_archive, PG_config, PG_text, PG_game_install, PG_lua }, { -1, -1, -1, -1 }, pt_w_modder, pt_a_modder },
    { "emulator", "Emulator fan", "Each console of your childhood, in one folder.", 3, false, { PG_rom, PG_gamesave, PG_archive, PG_diskimage, PG_png, PG_config }, { -1, -1, -1, -1 }, pt_w_emulator, pt_a_emulator },
    { "minecrafter", "Minecraft builder", "Worlds, schematics and one more resource pack.", 3, false, { PG_minecraft, PG_archive, PG_png, PG_config, PG_screenshot, PG_java }, { -1, -1, -1, -1 }, pt_w_minecrafter, pt_a_minecrafter },
    { "musiccollector", "Music collector", "Albums with tags, covers and track numbers.", 3, false, { PG_audio, PG_photo, PG_playlist, PG_lossless, -1, -1 }, { -1, -1, -1, -1 }, pt_w_musiccollector, pt_a_musiccollector },
    { "memecollector", "Meme collector", "A reaction picture for each occasion.", 3, false, { PG_memeimg, PG_png, PG_photo, PG_video, PG_screenshot, -1 }, { -1, -1, -1, -1 }, pt_w_memecollector, pt_a_memecollector },
    { "gooner", "Gooner", "Clear your history. We saw the folder names.", 3, true, { PG_video, PG_photo, PG_memeimg, PG_png, PG_archive, -1 }, { -1, -1, -1, -1 }, pt_w_gooner, pt_a_gooner },
    { "pirate", "Pirate", "You do not buy what you can download.", 3, true, { PG_torrent, PG_video, PG_archive, PG_exe, PG_diskimage, PG_subtitle }, { -1, -1, -1, -1 }, pt_w_pirate, pt_a_pirate },
    { "tabletop", "Dungeon master", "Campaigns, maps and character sheets.", 3, false, { PG_pdf, PG_png, PG_photo, PG_worddoc, PG_markdown, PG_audio }, { -1, -1, -1, -1 }, pt_w_tabletop, pt_a_tabletop },
    { "chessplayer", "Chess player", "Openings, games and engine files.", 3, false, { PG_chess, PG_pdf, PG_ebook, PG_database, -1, -1 }, { -1, -1, -1, -1 }, pt_w_chessplayer, pt_a_chessplayer },
    { "wallpapercollector", "Wallpaper collector", "A new background each day of the year.", 3, false, { PG_photo, PG_png, PG_video, -1, -1, -1 }, { -1, -1, -1, -1 }, pt_w_wallpapercollector, pt_a_wallpapercollector },
    { "datahoarder", "Data hoarder", "You delete nothing. The drives agree.", 4, false, { PG_video, PG_archive, PG_diskimage, PG_photo, PG_pdf, PG_audio }, { -1, -1, -1, -1 }, pt_w_datahoarder, pt_a_datahoarder },
    { "downloadhoarder", "Download hoarder", "Downloads is your home folder.", 4, false, { PG_exe, PG_archive, PG_pdf, PG_photo, PG_partial, PG_dup }, { PS_downloads, -1, -1, -1 }, pt_w_downloadhoarder, pt_a_downloadhoarder },
    { "screenshothoarder", "Screenshot hoarder", "You took a screenshot of that. You never looked at it again.", 4, false, { PG_screenshot, PG_png, -1, -1, -1, -1 }, { -1, -1, -1, -1 }, pt_w_screenshothoarder, pt_a_screenshothoarder },
    { "desktopdumper", "Desktop dumper", "The desktop holds all of it. The wallpaper is a memory.", 4, false, { PG_shortcut, PG_dup, PG_worddoc, PG_pdf, PG_photo, PG_archive }, { PS_desktop, -1, -1, -1 }, pt_w_desktopdumper, pt_a_desktopdumper },
    { "dupkeeper", "Copy keeper", "final, final2 and final_real_this_one.", 4, false, { PG_dup, PG_worddoc, PG_pdf, PG_photo, PG_archive, -1 }, { -1, -1, -1, -1 }, pt_w_dupkeeper, pt_a_dupkeeper },
    { "neatfreak", "Neat freak", "Each file has a folder, and each folder has a date.", 4, false, { PG_pdf, PG_worddoc, PG_photo, PG_sheet, -1, -1 }, { -1, -1, -1, -1 }, pt_w_neatfreak, pt_a_neatfreak },
    { "archivist", "Archivist", "Backups of the backups, with the year in the name.", 4, false, { PG_archive, PG_backup, PG_diskimage, PG_email, PG_database, PG_photo }, { -1, -1, -1, -1 }, pt_w_archivist, pt_a_archivist },
    { "installercollector", "Installer collector", "You keep each setup file, for safety.", 4, false, { PG_exe, PG_diskimage, PG_archive, PG_text, PG_key, -1 }, { -1, -1, -1, -1 }, pt_w_installercollector, pt_a_installercollector },
    { "minimalist", "Minimalist", "A clean disk and a clear mind.", 4, false, { -1, -1, -1, -1, -1, -1 }, { PS_files, PS_desktop, PS_downloads, PS_apps }, pt_w_minimalist, pt_a_minimalist },
    { "newhere", "New here", "The disk is almost empty. Welcome.", 4, false, { -1, -1, -1, -1, -1, -1 }, { PS_files, PS_desktop, PS_downloads, PS_apps }, pt_w_newhere, pt_a_newhere },
    { "casual", "Casual user", "Some photos, some documents and a browser.", 4, false, { -1, -1, -1, -1, -1, -1 }, { -1, -1, -1, -1 }, pt_w_casual, pt_a_casual },
    { "cryptobro", "Crypto bro", "To the moon. The seed phrase is in a text file.", 5, true, { PG_crypto, PG_dataset, PG_png, PG_pdf, PG_sheet, PG_text }, { -1, -1, -1, -1 }, pt_w_cryptobro, pt_a_cryptobro },
    { "trader", "Trader", "Charts, back tests and a strategy that will work this time.", 5, false, { PG_trading, PG_dataset, PG_sheet, PG_pdf, PG_png, PG_screenshot }, { -1, -1, -1, -1 }, pt_w_trader, pt_a_trader },
    { "traveler", "Traveler", "Boarding passes, tracks and photos of 40 airports.", 5, false, { PG_gps, PG_photo, PG_camera, PG_pdf, PG_video, -1 }, { -1, -1, -1, -1 }, pt_w_traveler, pt_a_traveler },
    { "athlete", "Athlete", "Each run has a file. Each file has a heart rate.", 5, false, { PG_gps, PG_sheet, PG_pdf, PG_photo, PG_video, -1 }, { -1, -1, -1, -1 }, pt_w_athlete, pt_a_athlete },
    { "familyarchivist", "Family archivist", "Each birthday and each holiday since 2004.", 5, false, { PG_photo, PG_camera, PG_video, PG_pdf, -1, -1 }, { -1, -1, -1, -1 }, pt_w_familyarchivist, pt_a_familyarchivist },
    { "homecook", "Home cook", "Recipes from four countries and one grandmother.", 5, false, { PG_pdf, PG_worddoc, PG_photo, PG_text, PG_ebook, -1 }, { -1, -1, -1, -1 }, pt_w_homecook, pt_a_homecook },
    { "stargazer", "Stargazer", "Light frames, dark frames and many cold nights.", 5, false, { PG_astro, PG_photo, PG_rawphoto, PG_png, PG_video, -1 }, { -1, -1, -1, -1 }, pt_w_stargazer, pt_a_stargazer },
};

#endif
