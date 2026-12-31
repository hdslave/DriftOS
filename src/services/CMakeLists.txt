# services/: worker-thread services above the engine (plan §3): store (atomic saves, bundle, autosave), library
# (sample files, decoding, the sample pool), interop, universal (UNIVERSAL PROJECT LOADING: other apps' projects,
# universal/README.md), decks (the songs of DECK tracks), analysis (AUDIO INPUT BPM, the AUDIO IN sync's beat tracker).
# May include base, hal, model, params, edit, dsp.
app_module(services
    SOURCES
        analysis/BeatTracker.cpp
        analysis/BpmDetector.cpp
        decks/DeckStreamer.cpp
        decks/SongBeats.cpp
        decks/SongCodec.cpp
        decks/SongListener.cpp
        decks/SongReader.cpp
        decks/SongScan.cpp
        decks/SongStore.cpp
        store/AtomicWriter.cpp
        store/Autosave.cpp
        store/Bundle.cpp
        store/FreezeFiles.cpp
        store/Cbor.cpp
        store/JsonDump.cpp
        store/Pace.cpp
        store/ProjectCopy.cpp
        store/Resume.cpp
        library/AudioFile.cpp
        library/CompressedAudio.cpp
        library/Decoder.cpp
        library/DigestSource.cpp
        library/FileOps.cpp
        library/Hash.cpp
        library/Locations.cpp
        library/LongSamples.cpp
        library/Overview.cpp
        library/PcmReader.cpp
        library/PreviewService.cpp
        library/Resampler.cpp
        library/SampleLibrary.cpp
        library/SamplePool.cpp
        library/SampleStreamer.cpp
        library/SfzFiles.cpp
        library/StreamScheduler.cpp
        library/TrackSamples.cpp
        library/Workers.cpp
        interop/sp16/EarlierRetrigs.cpp
        interop/sp16/Exporter.cpp
        interop/sp16/Importer.cpp
        interop/sp16/MigrationReport.cpp
        interop/sp16/PrjBundle.cpp
        interop/sp16/ProjectSidecar.cpp
        interop/sp16/PropDesc.cpp
        interop/sp16/StepMatrix.cpp
        interop/sp16/StepNotes.cpp
        interop/sp16/StockDisk.cpp
        interop/sp16/StockEdits.cpp
        interop/sp16/StockPackage.cpp
        interop/sp16/StockZip.cpp
        interop/sp16/StockIR.cpp
        interop/sp16/ValueTreeCodec.cpp
        universal/Adapter.cpp
        universal/Detect.cpp
        universal/Sources.cpp
        universal/Universal.cpp
        universal/sources/Freesp16.cpp
        universal/sources/Freesp16Family.cpp
        universal/sources/LiveSp16.cpp
        universal/sp16app/TristanPlugins.cpp
        universal/sp16app/TristanSidecar.cpp
        universal/sp16app/TristanUpdate.cpp
    DEPS app::base app::dsp app::model app::params app::edit
    LIBS app::zlib app::dr_codecs)
# The vendored FLAC decoder's vector sums overflow on a damaged file. They are to wrap, as the processor's do.
set_source_files_properties(decks/SongCodec.cpp PROPERTIES COMPILE_OPTIONS "-fwrapv")
