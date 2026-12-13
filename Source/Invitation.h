#pragma once
#include <juce_core/juce_core.h>

namespace collab
{
// A private-network address, never an authentication token.
struct Invitation
{
    juce::String address, name;
    int port = 0, protocol = 0;

    static bool validPort (const juce::String& value)
    {
        return value.isNotEmpty() && value.length() <= 5 && value.containsOnly ("0123456789")
               && value.getIntValue() > 0 && value.getIntValue() <= 65535;
    }

    juce::String encode() const
    {
        return "cotostudio://" + address + ":" + juce::String (port) + "/" + juce::String (protocol)
               + "/" + juce::URL::addEscapeChars (name.substring (0, 30), true);
    }

    static Invitation parse (const juce::String& text, const juce::String& manualPort)
    {
        if (text.isEmpty() || text.length() > 512)
            return {};

        if (! text.startsWith ("cotostudio://"))
        {
            if (! validPort (manualPort) || text.contains ("://") || text.startsWithIgnoreCase ("cotostudio:")
                || text.containsAnyOf (" /\r\n\t?#"))
                return {};
            return { text, {}, manualPort.getIntValue(), 0 };
        }

        auto parts = juce::StringArray::fromTokens (text.substring (13), "/", "");
        if (parts.size() != 3 || ! validPort (parts[1]))
            return {};

        auto address = parts[0].upToFirstOccurrenceOf (":", false, false);
        auto port = parts[0].fromFirstOccurrenceOf (":", false, false);
        auto octets = juce::StringArray::fromTokens (address, ".", "");
        if (! validPort (port) || octets.size() != 4 || octets[0] != "100"
            || octets[1].getIntValue() < 64 || octets[1].getIntValue() > 127)
            return {};

        for (auto& octet : octets)
            if (octet.length() > 3 || octet != juce::String (octet.getIntValue()) || octet.getIntValue() > 255
                || octet.getIntValue() < 0)
                return {};

        auto name = juce::URL::removeEscapeChars (parts[2]);
        if (name.trim().isEmpty() || name.length() > 30 || name.containsAnyOf ("\r\n\t"))
            return {};
        return { address, name, port.getIntValue(), parts[1].getIntValue() };
    }
};
}
