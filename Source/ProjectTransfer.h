#pragma once
#include <JuceHeader.h>

// Blocking operations for saved projects. Both reserve a NEW output directory.
// The caller keeps both copies even when the optional local comparison conflicts.
namespace transfer
{
    bool isPortableCopy (const juce::File& song);
    juce::Result pack (const juce::File& song, const juce::File& newFolder);
    juce::Result unpack (const juce::File& package, const juce::File& newFolder,
                         const juce::File& localSong, bool& conflict);
}
