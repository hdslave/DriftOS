// services/library/SfzFiles.h: the samples and included parts of an SFZ instrument, found as the Palette plug-in does.
#include "LibraryTestAudio.h"
#include "services/library/SfzFiles.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Names = std::vector<std::string>;
using services::library::sfzFiles;

namespace
{
struct Rig
{
    void write(const std::string& name, const std::string& text) const
    {
        fs::create_directories((folder / name).parent_path());
        std::ofstream(folder / name, std::ios::binary) << text;
    }
    Names of(const std::string& text) const
    {
        write("test.sfz", text);
        return sfzFiles(folder / "test.sfz");
    }
    libtest::TempDir tmp {"sfz-files"};
    fs::path folder = tmp.dir() / "Samples" / "Kit";
};
} // namespace

TEST_CASE("sfz: the samples of the regions, each once", "[sfz]")
{
    const Rig rig;
    CHECK(rig.of("<region> sample=a.wav key=60\n<region> sample=b.wav\n<region>sample=a.wav lokey=1") == Names {"a.wav", "b.wav"});
    CHECK(rig.of("<group> sample=a.wav\n<region> key=1\n<region> key=2 sample=b.wav\n<region> key=3") == Names {"a.wav", "b.wav"});
    CHECK(rig.of("<global> sample=g.wav <master> <group> <region> <master> sample=m.wav <group> <region> "
                 "<group> sample=x.wav <group> <region>") == Names {"g.wav", "m.wav"});
    CHECK(rig.of("<global> sample=g.wav <region> <group> sample=x.wav <global> <region>") == Names {"g.wav"});
    CHECK(rig.of("<global> <master> sample=m.wav <region> <group> sample=x.wav <master> <region>") == Names {"m.wav"});
    CHECK(rig.of("<group> sample=a.wav").empty()); // no region plays it
    CHECK(rig.of("<group> sample=a.wav <region> sample=\nkey=1") == Names {"a.wav"});
    CHECK(rig.of("<curve> sample=a.wav <region> sample=*sine <region> sample=*silence").empty());
    CHECK(rig.of("<REGION> SAMPLE=A.WAV") == Names {"A.WAV"});
    CHECK(rig.of("").empty());
    CHECK(sfzFiles(rig.folder / "not-there.sfz").empty());
}

TEST_CASE("sfz: a name can have spaces and quotes, and ends where another opcode or a comment begins", "[sfz]")
{
    const Rig rig;
    CHECK(rig.of("<region> sample=Grand Piano A4.wav lokey=60 hikey=61\n") == Names {"Grand Piano A4.wav"});
    CHECK(rig.of("<region> sample=Grand Piano A4.wav   lokey = 60") == Names {"Grand Piano A4.wav"});
    CHECK(rig.of("<region> sample=\"A=4 b=5.wav\" key=3") == Names {"A=4 b=5.wav"});
    CHECK(rig.of("<region> sample=a b.wav // key=3\n<region> sample=c d.wav /* x */ key=3 <region> sample=e.wav<region>") ==
          Names {"a b.wav", "c d.wav", "e.wav"});
    CHECK(rig.of("// <region> sample=no.wav\n/* <region>\nsample=no.wav */ <region> sample=yes.wav") == Names {"yes.wav"});
    CHECK(rig.of("\xEF\xBB\xBF<region>\rsample=a.wav\rkey=3\r<region>\r\nsample=b.wav\r\n") == Names {"a.wav", "b.wav"});
    CHECK(rig.of("<region> sample=a.wav // the first\r<region> sample=b.wav\r") == Names {"a.wav", "b.wav"});
    CHECK(rig.of("<region> stray words sample=a.wav = & % <region> sample= <region> key=1 sample=b.wav") == Names {"a.wav", "b.wav"});
}

TEST_CASE("sfz: default_path comes before each name, until the next control header", "[sfz]")
{
    const Rig rig;
    CHECK(rig.of("<control> default_path=Low\\Notes/ <region> sample=a.wav <region> sample=..\\High\\b.wav\n"
                 "<control> note_offset=1 <region> sample=c.wav <control> default_path=x_ <region> sample=d.wav") ==
          Names {"Low/Notes/a.wav", "Low/Notes/../High/b.wav", "c.wav", "x_d.wav"});
    CHECK(rig.of("<control> default_path=A/\n<group> sample=a.wav <control> default_path=B/ <region> key=1") ==
          Names {"B/a.wav"});
    CHECK(rig.of("<region> default_path=no/ sample=a.wav") == Names {"a.wav"});
}

TEST_CASE("sfz: macros, the longest name first", "[sfz]")
{
    const Rig rig;
    CHECK(rig.of("#define $KIT Drums\n#define $KITS Many\n#define $EXT wav <region> sample=$KIT/a.$EXT\n"
                 "<region> sample=$KITS/b.$EXT <region> sample=$KITX.$EXT <region> sample=$NO.wav") ==
          Names {"Drums/a.wav", "Many/b.wav", "DrumsX.wav", "$NO.wav"});
    CHECK(rig.of("#define $A one\n#define $B $A.wav\n<region> sample=$B\n#define $A two\n<region> sample=$B $A=3") ==
          Names {"one.wav"});
    CHECK(rig.of("#define $S sample\n<region> $S=a.wav") == Names {"a.wav"});
}

TEST_CASE("sfz: an included part is one of the files, and goes on where the instrument was", "[sfz]")
{
    const Rig rig;
    rig.write("Parts/low.sfz", "sample=low.wav\n#include \"Parts/more.sfz\"\n");
    rig.write("Parts/more.sfz", "<region> sample=$NAME.wav\n");
    CHECK(rig.of("#define $NAME more\n<region>\n#include \"Parts/low.sfz\"\n#include \"Parts/none.sfz\"\n<region> sample=b.wav") ==
          Names {"Parts/low.sfz", "Parts/more.sfz", "low.wav", "Parts/none.sfz", "more.wav", "b.wav"});
    rig.write("self.sfz", "<region> sample=a.wav\n#include \"self.sfz\"\n");
    CHECK(sfzFiles(rig.folder / "self.sfz") == Names {"self.sfz", "a.wav"}); // no player reads it: the search ends
}

TEST_CASE("sfz: only what is below the instrument's folder or in the same Samples folder is its own", "[sfz]")
{
    const Rig rig;
    CHECK(rig.of("<region> sample=../Shared/a.wav <region> sample=../../a.wav <region> sample=/etc/a.wav "
                 "<region> sample=C:/a.wav <region> sample=x/../b.wav <region> sample=.. <region> sample=../Kit") ==
          Names {"../Shared/a.wav", "a.wav", "x/../b.wav", "../Kit"});
    CHECK(rig.of("<region> sample=./a.wav <region> sample=b/./c.wav <region> sample=a.wav <region> sample=b/. "
                 "<region> sample=b/ <region> sample=x/../../../a.wav") == Names {"a.wav", "b/c.wav", "b"});
    const auto alone = rig.tmp.dir() / "Instruments" / "Piano";
    fs::create_directories(alone);
    std::ofstream(alone / "p.sfz") << "<region> sample=../a.wav <region> sample=deep/b.wav";
    CHECK(sfzFiles(alone / "p.sfz") == Names {"a.wav", "deep/b.wav"});
    std::ofstream(alone.parent_path() / "a.wav") << "a"; // not a folder of samples: another instrument's, maybe
    CHECK(sfzFiles(alone / "p.sfz") == Names {"a.wav", "deep/b.wav"});
}

TEST_CASE("sfz: a file that is not where the instrument says is found by the last parts of its path", "[sfz]")
{
    const Rig rig;
    for (const auto* name : {"wav/a.wav", "../Drums/Old/b.wav", "c.wav", "../d.wav", "Old/e.wav", "../Drums/Old/e.wav", "f/g.wav",
                             "../../far.wav", "../../x/far.wav", "../lost/c.wav", "../c.wav"})
        rig.write(name, name);
    const auto one = [&rig](const std::string& name) { return rig.of("<region> sample=" + name); };
    CHECK(one("C:\\Kits\\wav\\a.wav") == Names {"wav/a.wav"});
    CHECK(one("/home/me/Drums/Old/b.wav") == Names {"../Drums/Old/b.wav"});
    CHECK(one("gone/c.wav") == Names {"c.wav"});
    CHECK(one("gone/d.wav") == Names {"gone/d.wav"});             // a name alone only counts in the instrument's folder
    CHECK(one("D:/Drums/Old/e.wav") == Names {"../Drums/Old/e.wav"}); // the longest end of the path first
    CHECK(one("D:/New/Old/e.wav") == Names {"Old/e.wav"});        // then the nearest folder
    // Through a folder that is not there, too. The last parts of the path would lead to another file, or to none.
    CHECK(one("gone/../wav/a.wav") == Names {"wav/a.wav"});
    CHECK(one("lost/.././c.wav") == Names {"c.wav", "../lost/c.wav"}); // the other one is what Palette 0.1.0 plays
    CHECK(rig.of("<control> default_path=gone\\ <region> sample=..\\..\\d.wav") == Names {"../d.wav"});
    CHECK(one("wav/../c.wav") == Names {"wav/../c.wav"});         // as the instrument says, where that is enough
    CHECK(rig.of("<control> default_path=wav <region> sample=../../c.wav") == Names {"wav/../../c.wav"});
    CHECK(rig.of("<control> default_path=gone <region> sample=../../c.wav") == Names {"../c.wav", "c.wav"});
    CHECK(one("C:/x/far.wav") == Names {"far.wav"});              // it may not have that one
    CHECK(rig.of("<control> default_path=wav <region> sample=a.wav") == Names {"wav/a.wav"}); // without its last stroke
    CHECK(rig.of("<control> default_path=C:\\f <region> sample=g.wav") == Names {"f/g.wav"});
    CHECK(one("1/2/3/4/5/f/g.wav") == Names {"f/g.wav"});
    rig.write("4/5/6/7/8/9/h.wav", "seven parts are one too many");
    CHECK(one("C:/4/5/6/7/8/9/h.wav") == Names {"h.wav"});

    // An included part too, but never one that is still being read.
    rig.write("Parts/low.sfz", "<region> sample=low.wav\n#include \"C:/Parts/low.sfz\"\n#include \"C:/Kit/test.sfz\"\n");
    CHECK(rig.of("#include \"D:/Parts/low.sfz\"\n<region> sample=c.wav") ==
          Names {"Parts/low.sfz", "low.sfz", "test.sfz", "low.wav", "c.wav"});
}

TEST_CASE("sfz: a copy of an instrument has its own files first, then those of the other one", "[sfz]")
{
    const Rig rig;
    const auto copy = rig.tmp.dir() / "Song.sixteen/plugin-files/shared/Samples/Kit";
    const std::string text = "<region> sample=C:/Kits/wav/a.wav <region> sample=b.wav <region> sample=C:/Drums/c.wav <region> sample=d.wav";
    rig.write("k.sfz", text);
    for (const auto* name : {"Kits/wav/a.wav", "b.wav", "../Drums/c.wav"})
        rig.write(name, "of the library");
    fs::create_directories(copy / "wav");
    std::ofstream(copy / "k.sfz") << text;
    std::ofstream(copy / "wav/a.wav") << "of the project";
    CHECK(sfzFiles(copy / "k.sfz") == Names {"wav/a.wav", "b.wav", "c.wav", "d.wav"});
    CHECK(sfzFiles(copy / "k.sfz", rig.folder / "k.sfz") == Names {"wav/a.wav", "b.wav", "../Drums/c.wav", "d.wav"});
    CHECK(sfzFiles(copy / "k.sfz", rig.folder / "gone.sfz").size() == 4);
}

TEST_CASE("sfz: the search ends where every player gives up", "[sfz]")
{
    const Rig rig;
    rig.write("big.sfz", "<region> sample=no.wav\n" + std::string(2 << 20, ' '));
    CHECK(rig.of("<region> sample=a.wav\n<region> #include \"big.sfz\"\n<region> sample=b.wav") == Names {"a.wav", "big.sfz"});

    rig.write("half.sfz", "<region> sample=h.wav\n" + std::string(3 << 19, ' ') + "\n<region>"); // two of them are too much
    const std::string half = "#include \"half.sfz\"\n";
    CHECK(rig.of(half + "<region> sample=b.wav") == Names {"half.sfz", "h.wav", "b.wav"});
    CHECK(rig.of(half + half + "<region> sample=b.wav") == Names {"half.sfz", "h.wav"});

    std::string many;
    for (int i = 0; i < 100'000; ++i)
        many += "<a>";
    CHECK(rig.of("<region> sample=a.wav " + many + "<region> sample=b.wav") == Names {"a.wav"});

    const auto part = [](int n) { return "part" + std::to_string(n) + ".sfz"; };
    for (int n = 1; n < 9; ++n)
        rig.write(part(n), "#include \"" + part(n + 1) + "\"\n<region> sample=" + std::to_string(n) + ".wav\n<region>");
    CHECK(rig.of("#include \"" + part(4) + "\"\n").size() == 11); // parts 4 to 9, of which the last is not there
    const auto deep = rig.of("#include \"" + part(1) + "\"\n");
    CHECK(deep == Names {part(1), part(2), part(3), part(4), part(5), part(6), part(7)});
}
