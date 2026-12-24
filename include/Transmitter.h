// libflute - FLUTE/ALC library
//
// Copyright (C) 2021 Klaus Kühnhammer (Österreichische Rundfunksender GmbH & Co KG)
//               2025 British Broadcasting Corporation (David Waring <david.waring2@bbc.co.uk>)
//
// Licensed under the License terms and conditions for use, reproduction, and
// distribution of 5G-MAG software (the “License”).  You may not use this file
// except in compliance with the License.  You may obtain a copy of the License at
// https://www.5g-mag.com/reference-tools.  Unless required by applicable law or
// agreed to in writing, software distributed under the License is distributed on
// an “AS IS” BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express
// or implied.
//
// See the License for the specific language governing permissions and limitations
// under the License.
//
#pragma once
#include <boost/asio.hpp>
#include <boost/bind/bind.hpp>
#include <atomic>
#include <chrono>
#include <functional>
#include <queue>
#include <string>
#include <map>
#include <set>
#include <mutex>
#include <optional>
//#include "File.h"
#include "AlcPacket.h"
#include "FileDeliveryTable.h"

namespace LibFlute {

  class File;

  /**
   *  FLUTE transmitter class. Construct an instance of this to send data through a FLUTE/ALC session.
   *
   *  The session can be active (sending packets) or inactive (sending of packets paused). This allows the FLUTE session to be
   *  suspended using the deactivate() method and later resumed using activate().
   *
   *  Threads: the io_context given to the constructor is run by one thread at a time, which sends the packets and calls the
   *  completion callback. activate() and deactivate() may be called from any thread (the io_context's, a handler, or one
   *  that is not running the io_context), more than once and at the same time. When deactivate() returns the Transmitter is
   *  inactive and none of its timers is armed, also when the io_context is not being run; a packet that was being sent
   *  meanwhile may still go out. activate() does not wait for the io_context: the first packet is sent when it runs.
   */
  class Transmitter {
    public:
     /**
      * FDT namespace enumeration
      */
      using FdtNamespace = FileDeliveryTable::FdtNamespace;


     /**
      * File Description object
      */
      class FileDescription {
      public:
        using date_time_type = std::chrono::system_clock::time_point;

        enum CompressionAlgorithm {
          COMPRESSION_NONE = 0,  //< No compression
          COMPRESSION_GZIP,      //< Use gzip compression when encoding the file
          COMPRESSION_DEFLATE    //< Use deflate compression when encoding the file
        };

        FileDescription() = delete;
       /**
        * Make a file description using the contents of a local file
        *
        * @param content_location The URL to use as the content location in the FDT when sending the file
        * @param filename The filename in the local filesystem of the file contents associated with this file description
        */
        FileDescription(const std::string &content_location, const std::string &filename);

       /**@{*/
       /**
        * Make a file description using the contents of a vector
        *
        * This does not copy the data, it only retains a reference to it. It is up to the application to ensure that the
        * data is retained in memory until it has finished with this file description and the Transmitter has finished sending
        * the file.
        *
        * @param content_location The URL to use as the content location in the FDT when sending the file
        * @param data The vector containing the file contents
        */
        FileDescription(const std::string &content_location, const std::vector<char> &data);
        FileDescription(const std::string &content_location, const std::vector<unsigned char> &data);
       /**@}*/

       /**
        * Make a file description using the contents of a memory buffer
        *
        * This does not copy the data, it only retains a reference to it. It is up to the application to ensure that the
        * data is retained in memory until it has finished with this file description and the Transmitter has finished sending
        * the file.
        *
        * @param content_location The URL to use as the content location in the FDT when sending the file
        * @param data A pointer to the memory buffer containing the file contents
        * @param length The size of the file contents in the memory buffer in bytes
        */
        FileDescription(const std::string &content_location, const char *data, size_t length);

       /**
        * Make a file description without contents
        *
        * Create a file description with just a URL location and no body content. The content can be added later using the
        * set_content() methods.
        *
        * @param content_location The URL to use as the content location in the FDT when sending the file
        * @see set_content()
        */
        FileDescription(const std::string &content_location);

       /**
        * Copy constructor
        *
        * This will make a copy of the file description.
        *
        * @param other The other file description to copy
        */
        FileDescription(const FileDescription &other);

       /**
        * Move constructor
        *
        * This will move the resources of the other file description into a new file description.
        *
        * @param other The other file description to move
        */
        FileDescription(FileDescription &&other);

       /**
        * Destructor
        *
        * Free all resources associated with this file description.
        */
        virtual ~FileDescription();

       /**
        * Copy operator
        *
        * This will make a copy of the other file description into this one.
        *
        * @param other The other file description to copy
        *
        * @return this file description
        */
        FileDescription &operator=(const FileDescription &other);

       /**
        * Move operator
        *
        * This will move the resources of the other file description into this one.
        *
        * @param other The other file description to move into this
        *
        * @return this file description
        */
        FileDescription &operator=(FileDescription &&other);

       /**
        * Equality operator
        *
        * Check if two file descriptions are equivalent
        */
        bool operator==(const FileDescription &other) const;

       /**
        * Has a Transmitter associated a TSI with this file?
        *
        * @return `true` if the TSI has been set
        */
        bool has_tsi() const { return _tsi.has_value(); };

       /**
        * Get the associated TSI value
        *
        * @return the TSI value associated with this file description or 0 if not set
        * @see has_tsi()
        */
        uint64_t tsi() const { return _tsi?_tsi.value():0; };

       /**
        * Get the TOI associated with this file description
        *
        * This is meaningless if has_tsi() is false.
        *
        * @return the TOI associated with this file description
        */
        uint32_t toi() const { return _file_entry.toi; };

       /**
        * Get the FDT file entry
        *
        * @return The current FDT File entry
        */
        const FileDeliveryTable::FileEntry &file_entry() const {
          return _file_entry;
        };

       /**
        * Get the data to be transmitted
        *
        * This will apply the compression standard currently set to the contents and provide a transfer buffer.
        *
        * @return The transfer data buffer pointer for the file contents. Use data_length() to get the transfer buffer size
        * @see set_compression()
        * @see data_length()
        */
        const char *data();

       /**
        * Get the length in bytes of the data to be transmitted
        *
        * This will apply the compression standard currently set to the contents and provide the resulting transfer buffer length.
        *
        * @return The transfer data buffer length in bytes. Use data() to get the transfer buffer pointer
        * @see set_compression()
        * @see data()
        */
        size_t data_length();

       /**
        * Set the compression algorithm
        *
        * This sets the compression algorithm that will be used to compress the file contents before sending.
        * This will reset the TOI if the compression algorithm is changed.
        *
        * @param compression The compression algorithm to set
        * @return this file description
        */
        FileDescription &set_compression(CompressionAlgorithm compression);

       /**
        * Set Content-Location
        *
        * @param location The location URL or filename.
        */
        FileDescription &set_content_location(const std::string &location);

       /**
        * Change the file contents using a local file
        *
        * This will alter the contents associated with this file description and replace them with the contents of the local file.
        * This will reset the TOI if the contents have changed.
        *
        * @param filename The local file path for the new contents
        * @return this file description
        */
        FileDescription &set_content(const std::string &filename);

       /**
        * Change the file contents using a memory buffer
        *
        * This will alter the contents associated with this file description and replace them with a reference to the memory buffer.
        * It is up to the application to ensure that the data is retained in memory until it has finished with this file
        * description and the Transmitter has finished sending the file.
        * This will reset the TOI if the contents have changed.
        *
        * @param data The in memory buffer to use for the new file contents
        * @param data_length The length of the contents in the memory buffer
        * @return this file description
        */
        FileDescription &set_content(const char *data, size_t data_length);

       /**@{*/
       /**
        * Change the file contents using a vector
        *
        * This will alter the contents associated with this file description and replace them with a reference to the contents of
        * the vector. It is up to the application to ensure that the data is retained in memory until it has finished with this
        * file description and the Transmitter has finished sending the file.
        * This will reset the TOI if the contents have changed.
        *
        * @param data The vector to use for the new file contents
        * @return this file description
        */
        FileDescription &set_content(const std::vector<char> &data);
        FileDescription &set_content(const std::vector<unsigned char> &data);
       /**@}*/

       /**
        * Change the file content type
        *
        * This will set the `Content-Type` that is associated with this file.
        *
        * @param content_type The content type to set.
        * @return this file description
        */
        FileDescription &set_content_type(const std::string &content_type);

       /**
        * Change the file expiry time.
        *
        * This is the File element's own Expires attribute, an optional attribute of FileType in
        * the TS 26.346 annex L.6.1 profiled schema. It says when the file itself stops being
        * valid, and it is NOT the cache directive: see set_cache_expiry_time() for that. The two
        * were previously set together and could not be given different values.
        *
        * @param expiry_time The expiry time of the file in the FLUTE session.
        * @return this file description
        */
        FileDescription &set_expiry_time(const date_time_type &expiry_time);

       /**
        * Change the cache expiry time carried in the mbms2007:Cache-Control element.
        *
        * A separate value from set_expiry_time(): CacheControlType in the annex L.6.1 profiled
        * schema is an xs:choice of no-cache, max-stale and Expires, so at most one of those
        * appears, and the Expires it carries is a caching directive to intermediates rather than
        * a statement about the file's own validity. Leave it unset to emit no Cache-Control
        * element at all, which the schema permits since the element is minOccurs="0".
        *
        * @param expiry_time The cache expiry time.
        * @return this file description
        */
        FileDescription &set_cache_expiry_time(const date_time_type &expiry_time);

       /**
        *  Get the currently set expiry time
        *
        *  @return the expiry time of this file.
        */
        date_time_type get_expiry_time() const;

       /**
        *  Set the ETag value for the file
        *
        *  Set to the empty string to remove the ETag.
        *
        *  @param etag The ETag to set
        *  @return this file description
        */
        FileDescription &set_etag(const std::string &etag);

       /**
        *  Get the current ETag value
        *
        *  @return The current ETag value for the file
        */
        const std::string &get_etag() const;

       /**
        *  Set File@Repair-Start, the earliest date-time at which unicast repair may be started for the file
        *
        *  TS 26.346 V19.3.0 clause 7.2.9 and the schemas of clauses 7.2.10.1 and L.6.1. Not carried when unset.
        *
        *  @param repair_start The date-time, or std::nullopt to remove the attribute
        *  @return this file description
        */
        FileDescription &set_repair_start(const std::optional<std::chrono::system_clock::time_point> &repair_start);

       /**
        *  Get File@Repair-Start
        */
        const std::optional<std::chrono::system_clock::time_point> &get_repair_start() const;

       /**
        *  Set File@Repair-Limit-Percentage, the most unicast repairs a client may attempt over the last 100 objects
        *  received on the session
        *
        *  TS 26.346 V19.3.0 clause 7.2.9 and the schemas of clauses 7.2.10.1 and L.6.1. Not carried when unset.
        *
        *  @param limit The value, or std::nullopt to remove the attribute
        *  @return this file description
        */
        FileDescription &set_repair_limit_percentage(const std::optional<uint32_t> &limit);

       /**
        *  Get File@Repair-Limit-Percentage
        */
        const std::optional<uint32_t> &get_repair_limit_percentage() const;

       /**
        *  Set File@FEC-Redundancy-Level, the level of FEC redundancy in percent that is used for the delivery of the object
        *
        *  Written to the FDT only outside the 3GPP profile, which does not carry it, and not carried when unset. It describes the
        *  redundancy that the sender applies; it does not set it. Basis: 3GPP TS 26.346 V19.3.0, clauses 7.2.16 and L.4.4.
        *
        *  @param level The percentage, or std::nullopt to remove the attribute
        *  @return this file description
        */
        FileDescription &set_fec_redundancy_level(const std::optional<uint32_t> &level);

       /**
        *  Get File@FEC-Redundancy-Level
        */
        const std::optional<uint32_t> &get_fec_redundancy_level() const;

      protected:
        friend class Transmitter;
       /**
        * Set the TSI (used by the Transmitter class)
        *
        * @param val The new TSI value
        * @return this file description
        */
        FileDescription &tsi(uint64_t val) { _tsi = val; return *this; };
       /**
        * Set the TOI (used by the Transmitter class)
        *
        * @param val The new TOI value
        * @return this file description
        */
        FileDescription &toi(uint32_t val) { _file_entry.toi = val; return *this; };

       /**
        * Get the TOI before reset
        *
        * @return The TOI as it was before the TOI was reset for file changes. 0 means no previous TOI.
        */
        uint32_t previous_toi() const { return _previous_toi; };

       /**
        * Reset the previous TOI value
        *
        * @return this file description
        */
        FileDescription &reset_previous_toi() { _previous_toi = 0; return *this; };

       /**
        * Merge the FecOti values
        *
        * Takes any values that are unset in _file_entry.fec_oti from @p fec_oti.
        *
        * @param fec_oti The FecOti to merge values from.
        */
        FileDescription &merge_fec_oti(const FecOti &fec_oti);

      private:
        void _attach_file(const std::string &filename);
        void _free_file_data();
        void _calculate_file_entry();
        void _reset_toi(); //< Zero the TOI for reassignment, remembering the old value in _previous_toi

        std::optional<uint64_t> _tsi; //< The last TSI this file was associated with
        FileDeliveryTable::FileEntry _file_entry; //< The FDT File entry values to use
        CompressionAlgorithm _compression_type;   //< The compression to apply to _data
        std::string _filename;                    //< The filename that _data was loaded from, empty for no local file
        int _file_handle;                         //< The file handle of the open _filename
        const char *_data;                        //< The uncompressed file contents (may be mapped file)
        size_t _data_length;                      //< The length of the uncompressed file contents
        uint32_t _previous_toi = 0;                //< TOI this description held before a content/compression
                                                    //< change zeroed it for reassignment, so the Transmitter can
                                                    //< remove that now-orphaned FDT entry; 0 once consumed
      };

     /**
      *  Definition of a file transmission completion callback function that can be
      *  registered through ::register_completion_callback.
      *
      *  @param toi TOI of the file that has completed transmission
      */
      typedef std::function<void(uint32_t)> completion_callback_t;

     /**
      *  Constructor.
      *
      *  Creates a Transmitter object.
      *
      *  If @p tunnel_endpoint is given a value then:
      *  - @p destination_address is the encapsulated destination IP addresses.
      *  - If @p source_address has a value then this is used as the encapsulated source IP address, if not then the source
      *    address of the connection to @p tunnel_endpoint is used.
      *
      *  If @p tunnel_endpoint is not given a value then:
      *  - @p destination_address is the destination address for the connection.
      *  - If @p source_address has a value then an attempt will be made to bind the local end of the connection to this address.
      *    If the attempt is unsuccessful then a std::runtime_error exception will be thrown.
      *
      *  @param destination_address Target (multicast) address, if @p tunnel_endpoint is given then this is the encapsulated
      *                             destination IP address
      *  @param port Target port
      *  @param tsi TSI value for the session
      *  @param mtu Path MTU to size FLUTE packets for
      *  @param rate_limit Transmit rate limit (in kbps)
      *  @param io_context Boost io_context to run the socket operations in (must be provided by the caller)
      *  @param tunnel_endpoint Tunnelling endpoint address (default: no tunnelling)
      *  @param fdt_namespace Which XML namespace to use for the FDT (default: none)
      *  @param active Start as active/inactive FLUTE session (default: active)
      *  @param source_address Source address (default: automatically assign source address)
      *  @param content_fec_oti FEC scheme to protect this session's content with (default: no value,
      *                         meaning Compact No-Code -- today's behaviour, unchanged). Only
      *                         encoding_id, max_source_block_length and max_number_of_encoding_symbols
      *                         are read from it; encoding_symbol_length is always sized to this
      *                         Transmitter's own path MTU, and the Raptor-specific OTI fields
      *                         are computed fresh per file by LibFlute::File, not taken from here.
      *
      *  @throw boost::system::system_error When @p source_address is given a value and @p tunnel_endpoint has no value and the
      *                            address in @p source_address could not be bound as the local end of the connection.
      *  @throw std::runtime_error When @p tunnel_endpoint is of the other IP version than @p destination_address and
      *                            @p source_address has no value: the outer datagram is sent on a socket of the version of the tunnel
      *                            endpoint, the encapsulated one is of the version of the destination, and the address the outer one
      *                            leaves from cannot be the source of the encapsulated one.
      */
      Transmitter( const std::string& destination_address,
          short port, uint64_t tsi, unsigned short mtu,
          uint32_t rate_limit,
          boost::asio::io_context& io_context,
          const std::optional<boost::asio::ip::udp::endpoint>& tunnel_endpoint = std::nullopt,
          FdtNamespace fdt_namespace = FileDeliveryTable::FDT_NS_NONE,
          bool active = true,
          const std::optional<std::string>& source_address = std::nullopt,
          const std::optional<FecOti>& content_fec_oti = std::nullopt,
          Profile profile = Profile::None,
          uint32_t fec_redundancy_level = kDefaultFecRedundancyLevel);

     /**
      *  Default destructor.
      */
      virtual ~Transmitter();

     /**
      *  Get the FEC OTI this Transmitter applies to the content it sends
      *  (see the @p content_fec_oti constructor parameter).
      */
      const FecOti& fec_oti() const { return _fec_oti; }

     /**
      *  Get the File Delivery Table this Transmitter maintains for its
      *  content (mainly useful for inspecting/testing its serialised size
      *  and entry count -- e.g. to confirm a carousel-repeated send didn't
      *  leave a stale entry behind).
      */
      const FileDeliveryTable& fdt() const { return *_fdt; }

     /**
      * Get UDP Tunnel Address
      *
      * @return The optional UDP Tunnel Address for the Transmitter to use.
      */
      const std::optional<boost::asio::ip::udp::endpoint> &udp_tunnel_address() const { return _tunnel_endpoint; };

     /**
      * Set UDP Tunnel Address
      *
      * Sets the UDP tunnel endpoint to be a copy of @p new_tunnel_endpoint.
      *
      * @param new_tunnel_endpoint The new UDP tunnel endpoint to set.
      * @return This Transmitter object.
      */
      Transmitter &udp_tunnel_address(const boost::asio::ip::udp::endpoint &new_tunnel_endpoint);

     /**
      * Set UDP Tunnel Address
      *
      * Sets the UDP tunnel endpoint to be @p new_tunnel_endpoint. This moves the value from @p new_tunnel_endpoint.
      *
      * @param new_tunnel_endpoint The new UDP tunnel endpoint to set.
      * @return This Transmitter object.
      */
      Transmitter &udp_tunnel_address(boost::asio::ip::udp::endpoint &&new_tunnel_endpoint);

     /**
      * Set UDP Tunnel Address
      *
      * Sets the UDP tunnel endpoint to be a copy of the optional @p new_tunnel_endpoint.
      *
      * @param new_tunnel_endpoint The optional UDP tunnel endpoint to set.
      * @return This Transmitter object.
      */
      Transmitter &udp_tunnel_address(const std::optional<boost::asio::ip::udp::endpoint> &new_tunnel_endpoint);

     /**
      * Set UDP Tunnel Address
      *
      * Sets the UDP tunnel endpoint to be the optional @p new_tunnel_endpoint. This moves the value from @p new_tunnel_endpoint.
      *
      * The socket the packets are sent on follows the IP version of the tunnel endpoint, and is opened again when the new one is of the other
      * version, with the marking of the session. The room in a packet is that of the new endpoint, but the symbol length of the FEC OTI is the
      * one set when the Transmitter was constructed, so a change that makes the room smaller (a longer outer IP header) is not followed by
      * objects of more than one symbol.
      *
      * @param new_tunnel_endpoint The optional UDP tunnel endpoint to set.
      * @return This Transmitter object.
      *
      * @throw std::runtime_error When @p new_tunnel_endpoint is of the other IP version than the destination and there is no source address;
      *                           nothing is changed.
      */
      Transmitter &udp_tunnel_address(std::optional<boost::asio::ip::udp::endpoint> &&new_tunnel_endpoint);

     /**
      * Unset UDP Tunnel Address
      *
      * Removes the UDP tunnel endpoint. If the stream is active then it will switch back to multicast transmission.
      *
      * @return This Transmitter object.
      */
      Transmitter &udp_tunnel_address(const std::nullopt_t&);

     /**
      * Get Maximum Bit Rate
      *
      * Returns the maximum bit rate (MBR) value that the Transmitter is using. A 0 MBR means no limit.
      *
      * @return The maximum bit rate.
      */
     /**
      *  Read-only access to the session's current FDT, for tests that need to
      *  observe what the sender is advertising. Not part of the sending API.
      */

      uint32_t rate_limit() const { return _rate_limit; };

     /**
      * Set Maximum Bit Rate
      *
      * Sets the MBR for transmission. A value of 0 indicates no rate limit.
      *
      * @param limit The new MBR to set.
      * @return This Transmitter object.
      */
      Transmitter &rate_limit(uint32_t limit) { _rate_limit = limit; return *this; };

     /**
      * Get UDP Address for FLUTE session
      *
      * Gets the destination address for the FLUTE session packets. If the UDP tunnel address is set then the packets will be
      * tunnelled to the UDP tunnel address, otherwise packets are sent directly to the destination address.
      *
      * @return The current destination address.
      */
      const boost::asio::ip::udp::endpoint &endpoint() const { return _endpoint; };

     /**
      * Set UDP Address for FLUTE session
      *
      * Sets the destination address for FLUTE session packets. If the UDP Tunnel Address is not set then FLUTE packets will be
      * sent directly to this UDP endpoint. When a UDP Tunnel Address is set then FLUTE packets with this destination will be
      * tunnelled to the UDP Tunnel Address.
      *
      * @param address The IP address or hostname to set as the FLUTE packet destination address.
      * @param port The UDP port number to set as the FLUTE packet destination UDP port.
      *
      * @return This Transmitter object.
      */
      Transmitter &endpoint(const std::string &address, uint32_t port);

     /**@{*/
     /**
      * Set UDP Address for FLUTE session
      *
      * Sets the destination address for FLUTE session packets. If the UDP Tunnel Address is not set then FLUTE packets will be
      * sent directly to this UDP endpoint. When a UDP Tunnel Address is set then FLUTE packets with this destination will be
      * tunnelled to the UDP Tunnel Address.
      *
      * @param destination The UDP endpoint to set as the FLUTE packet destination address and port.
      *
      * @return This Transmitter object.
      */
      Transmitter &endpoint(const boost::asio::ip::udp::endpoint &destination);
      Transmitter &endpoint(boost::asio::ip::udp::endpoint &&destination);
     /**@}*/

     /**
      * Get the optional source address for the FLUTE session
      *
      * @return The optional source address being used.
      */
      const std::optional<boost::asio::ip::address> &source_address() const { return _source_address; };

     /**@{*/
     /**
      * Set the source address for FLUTE session
      *
      * Sets the optional source address to use for FLUTE session packets. If the UDP Tunnel Address is not set then the outgoing
      * socket will be bound to this address, if set. When a UDP Tunnel Address is set then this provides the source address for
      * encapsulated packets. If the source address is not set then a local address will be selected automatically.
      *
      * @param source The IP source address to use for FLUTE packets.
      *
      * @return This Transmitter object.
      *
      * @throw boost::system::system_error If UDP tunnel is not used and the UDP socket cannot be bound to @p source.
      * @throw std::runtime_error If @p source has no value while the UDP tunnel endpoint is of the other IP version than the destination:
      *                           the source of the encapsulated packets is then needed.
      */
      Transmitter &source_address(const std::optional<boost::asio::ip::address> &source);
      Transmitter &source_address(std::optional<boost::asio::ip::address> &&source);
     /**@}*/

     /**
      * Get the traffic class of the packets
      *
      * @return The octet that is set as the IPv4 Type-of-Service or the IPv6 Traffic Class of what the Transmitter sends, 0
      *         when none has been set.
      */
      uint8_t traffic_class() const { return _traffic_class; };

     /**
      * Set the traffic class of the packets
      *
      * Marks what the Transmitter sends, as the dscpMarking of an MBS Distribution Session asks of the MBSTF: @p traffic_class
      * is the octet of the IPv4 Type-of-Service field or of the IPv6 Traffic Class field, with the DSCP in its six high bits.
      * The two low bits, the ECN field, are outside the mask 0xFC that the marking is applied with and are sent as zero, so a
      * value that has been masked already and one that has not give the same marking.
      *
      * The marking is applied to the UDP socket the packets are sent on (IP_TOS, or IPV6_TCLASS for an IPv6 socket), which is
      * the datagram sent to the destination when no UDP tunnel is set and the outer datagram of the tunnel when it is, and
      * to the IPv4 Type-of-Service or IPv6 Traffic Class of the inner IP header that is built for a tunnel. A packet that is
      * sent after this returns carries it; the default is 0. May be called from any thread.
      *
      * @param traffic_class The octet to set, for example 0xB8 for the DSCP 46.
      *
      * @return This Transmitter object.
      *
      * @throw boost::system::system_error If the socket does not accept the marking; the previous marking then stays.
      */
      Transmitter &traffic_class(uint8_t traffic_class);

     /**
      *  Enable IPSEC ESP encryption of FLUTE payloads.
      *
      *  @param spi Security Parameter Index value to use
      *  @param aes_key AES key as a hex string (without leading 0x). Must be an even number of characters long.
      */
      void enable_ipsec( uint32_t spi, const std::string& aes_key, const std::string& auth_key = "");

     /**
      *  Transmit a file (deprecated).
      *
      *  @deprecated send(FileDescription*) should be used instead.
      *
      *  The caller must ensure the data buffer passed here remains valid until the completion callback
      *  for this file is called.
      *
      *  @param content_location URI to set in the content location field of the generated FDT entry
      *  @param content_type MIME type to set in the content type field of the generated FDT entry
      *  @param expires Expiry timestamp (based on NTP epoch)
      *  @param data Pointer to the data buffer (managed by caller)
      *  @param length Length of the data buffer (in bytes)
      *
      *  @return TOI of the file
      */
      uint16_t send(const std::string& content_location,
          const std::string& content_type,
          uint32_t expires,
          char* data,
          size_t length);

     /**
      *  Transmit a file.
      *  The caller must ensure the file description passed here remains valid until the completion callback
      *  for this file description is called.
      *
      *  The file description object passed in @a file_description may be updated by the Transmitter until the
      *  completion callback for this file description is called.
      *
      *  If a file description is reused then the TOI of the previous use is reused. This allows resends or
      *  updates to existing files to be transmitted.
      *
      *  @param file_description The file description object for the file to send
      *  @return TOI of the file.
      */
      uint16_t send(const std::shared_ptr<FileDescription> &file_description);

     /**
      *  Convenience function to get the current timestamp for expiry calculation
      *
      *  @return seconds since the NTP epoch
      */
      uint64_t seconds_since_epoch();

     /**
      *  Register a callback for file transmission completion notifications
      *
      *  @param cb Function to call on file completion
      */
      void register_completion_callback(completion_callback_t cb) { _completion_cb = cb; };

     /**
      *  Stop sending a file and drop its FDT entry.
      *
      *  Needed by a sender using retain_transmitted_in_fdt(): with retention on, nothing else ever
      *  removes an entry, so a caller that stops repeating an object must say so or its description
      *  would outlive it. Safe to call for a TOI that is not currently described.
      *
      *  @param toi TOI of the file to withdraw
      */
      void withdraw_file(uint32_t toi);

     /**
      *  Get whether transmitted files stay described in the FDT.
      */
      bool retain_transmitted_in_fdt() const { return _retain_transmitted_in_fdt; };

     /**
      *  Keep a file's FDT entry after its transmission completes, instead of removing it.
      *
      *  For a sender that repeats objects (an object carousel), the same object is re-sent under the
      *  TOI it already holds, so removing its entry on completion leaves it transmitted but
      *  undescribed. A receiver cannot recover an object whose TOI no FDT entry describes, and
      *  receivers join at arbitrary times, so retention is what makes a repeating object acquirable.
      *
      *  Leave this off for one-shot delivery, where removal is what bounds the table's growth.
      *
      *  @param retain true to keep entries for transmitted files
      */
      Transmitter &retain_transmitted_in_fdt(bool retain) { _retain_transmitted_in_fdt = retain; return *this; };

     /**
      *  Get how often the FDT is repeated, in seconds. An FDT Instance is valid for twice this.
      */
      unsigned fdt_repeat_interval() const { return _fdt_repeat_interval; };

     /**
      *  Set how often the FDT is repeated, in seconds; the default is 5. Each FDT Instance expires at twice this after it
      *  was made. While an object is being sent the FDT Instance is made again at every repeat, as a new instance with a
      *  later Expires, and when the transmission starts again (::activate), so an object that takes longer than that to send
      *  stays described by an instance that has not expired; once the objects have been sent the instance is no longer made
      *  again.
      *
      *  Applies from the next repeat. A value of 0 is refused.
      *
      *  @param seconds seconds between the repeats of the FDT
      */
      Transmitter &fdt_repeat_interval(unsigned seconds);

     /**
      *  The function that makes the octets of an FDT Instance into the octets that are sent as the object of TOI 0.
      */
      using fdt_wrapper_t = std::function<std::string(const std::string&)>;

     /**
      *  Set a function that wraps each FDT Instance before it is sent.
      *
      *  The function is given the XML of the FDT Instance and returns the octets that are sent as the FDT object of TOI 0 in
      *  its place, as when 3GPP TS 33.246 clause 6.6.3.2 has the FDT of a protected download session wrapped in a DCF of its
      *  own (see MbmsDownloadProtection). It is called once for each FDT Instance that is made; a repeat of an instance sends
      *  the octets that were made the first time, so that a receiver that combines the symbols of one instance gets one object.
      *  Whatever it returns is the length of the FDT object. An FDT Instance for which it throws, or returns nothing, is not
      *  sent (an FDT that is meant to be protected is not sent unprotected), and the error is logged.
      *
      *  Applies from the next FDT Instance that is made. An empty function, the default, sends the XML as it is.
      *
      *  @param wrapper The function that wraps the XML of an FDT Instance
      */
      Transmitter &fdt_wrapper(fdt_wrapper_t wrapper);

     /**
      * Activate the FLUTE session
      *
      * If the Transmitter is currently deactivated then the state is set to active and the FLUTE stream will start transmitting.
      * Sending of packets will start or resume until the deactivate() method is called or this Transmitter is destroyed.
      */
      void activate();

      /**
       * Deactivate the FLUTE session
       *
       * If the Transmitter is currently active then the FLUTE stream is halted and the state is changed to deactivated. Sending of
       * packets will be halted until the activate() method is called. Note that this will pause File transmission part way through
       * if a File is currently being transmitted.
       *
       * When @a finish_file_transmissions is `true` the Transmitter will remain active until the queued transmissions have
       * completed and will then become inactive. This allows applications to request deactivation without waiting for completion
       * callbacks and checking number_of_files().
       *
       * @param finish_file_transmissions If `true`, defer deactivation until all queued transmissions complete. If `false`
       *        (default), halt transmission immediately.
       */
      void deactivate(bool finish_file_transmissions = false);

     /**
      * Get number of files currently in queue for sending
      *
      * @return The number of files in the queue for sending.
      */
      size_t number_of_files() { std::lock_guard<std::mutex> guard(_files_mutex); return _files.size(); };

     /**
      * Signal that this session is ending: no further files will ever be added. Marks the FDT
      * as Complete (RFC 3926 clause 3.4.2, so receivers know the file set is final) and sets the LCT Close
      * Session flag (RFC 3451 clause 5.1, 'A' bit) on every packet sent from this point on, including for
      * files already in flight.
      */
      void close_session();

     /**
      * Signal that no further data will be sent for a specific TOI. Sets the LCT Close Object
      * flag (RFC 3451 clause 5.1, 'B' bit) on subsequent packets carrying that TOI.
      *
      * @param toi The TOI to close.
      */
      void close_object(uint32_t toi);

     /**
      * Can transmit compressed objects
      *
      * Check if the Transmitter Profile allows object compression.
      * @return `true` if the Profile configured for this Transmitter allows compressed objects to be sent, `false` otherwise.
      */
      bool can_compress_objects();

    private:
      void send_fdt();
      void send_next_packet();
      void send_close_session_packet();
      void fdt_send_tick(const boost::system::error_code& error);
      void start_fdt_repeat_timer();
      // Makes the FDT Instance that goes out next a new one, with an Expires of its own, if an object other than the FDT
      // is still being sent; returns whether it did, in which case send_fdt() is to be called. The FDT is left alone while
      // its own transmission is under way, unless replace_fdt_in_flight, which a transmission that starts again says.
      bool renew_fdt_for_unfinished_objects(bool replace_fdt_in_flight);
      // Makes the FDT Instance that goes out next a new one when an object is about to be sent again after the objects had
      // all been sent and the instance on the wire has expired, or is about to; returns whether it did, in which case
      // send_fdt() is to be called. Called with _fdt_mutex held.
      bool renew_fdt_for_object_starting_after_idle();

      void _complete_deactivation();

      void file_transmitted(uint32_t toi);

      void handle_send_to(const boost::system::error_code& error);

      /** Sets up the socket when it is opened: loopback and address reuse, the source address it is bound to where there is no tunnel, and
       *  the marking of the session. Called with the socket lock held, or from the constructor. */
      void configure_socket();
      /** Sets the Type-of-Service or Traffic Class of the socket, by the family it is open for. Called with the socket lock held. */
      void mark_socket(uint8_t marking);
      boost::asio::ip::udp::endpoint _endpoint;
      std::optional<boost::asio::ip::address> _source_address;

      /** Which obligation set this session is held to. Fixed at construction; the profile decides
       *  what may be signalled, so it cannot change once a session is running. */
      Profile _profile;
      boost::asio::ip::udp::socket _socket;
      boost::asio::io_context& _io_context;
      boost::asio::steady_timer _send_timer;
      boost::asio::steady_timer _fdt_timer;
      // Guards the changes of _active and every use of the two timers above, which asio does not allow from two threads at
      // once; activate() and deactivate() may be called from a thread other than the io_context's. _complete_deactivation()
      // takes it with _files_mutex held; nothing takes _files_mutex or _fdt_mutex while holding it.
      std::mutex _state_mutex;

      uint64_t _tsi;
      uint16_t _mtu;

      std::unique_ptr<FileDeliveryTable> _fdt;
      std::map<uint32_t, std::shared_ptr<File>> _files;
      std::mutex _files_mutex;
      // Guards _fdt, _fdt_string_storage and _fdt_serialised_instance_id. The FDT is changed by the
      // thread that calls send() and withdraw_file(), and by the io_context thread in
      // file_transmitted() and fdt_send_tick(); an unguarded to_string() walked file entries that
      // remove() was freeing. Recursive because send_fdt() is reached with the lock already held.
      // Lock order: this before _files_mutex (send_fdt() takes _files_mutex while holding it); no
      // code takes _files_mutex and then this one.
      std::recursive_mutex _fdt_mutex;
      // Backing storage for the FDT's own File object (TOI 0): send_fdt()
      // builds this from a local std::string whose lifetime must match the
      // TOI-0 File entry in _files, not just the send_fdt() call that
      // creates it - File only holds a raw pointer into this string's
      // buffer, and send_next_packet() reads through that pointer later,
      // asynchronously, well after send_fdt() would otherwise have returned
      // and the local string been destroyed. This closes the definite,
      // always-eventually-triggered dangling-pointer bug; it leaves a much
      // narrower residual risk if send_fdt() is called again (e.g. from
      // another file being added/removed) before the previous FDT's own
      // packets finish sending, since this single buffer would then be
      // overwritten while an old File's pointer still refers to it. FDT
      // content is tiny (a handful of file entries' XML) and normally
      // finishes transmitting well within one _fdt_repeat_interval, so this
      // is expected to be rare in practice; a fully robust fix would give
      // each File its own copy or ref-counted storage.
      std::string _fdt_string_storage;

      // See fdt_wrapper(). Guarded by _fdt_mutex.
      fdt_wrapper_t _fdt_wrapper;

      // FDT Instance ID whose serialisation _fdt_string_storage currently holds. A repeat of that
      // same instance must re-send those bytes unchanged (see send_fdt()); a different instance
      // re-serialises. UINT32_MAX means "nothing serialised yet".
      uint32_t _fdt_serialised_instance_id = UINT32_MAX;

      bool _session_closing = false;
      std::set<uint32_t> _closing_objects;

      // See retain_transmitted_in_fdt(). Off by default so one-shot senders keep the existing
      // remove-on-completion behaviour that bounds FDT growth.
      bool _retain_transmitted_in_fdt = false;

      // Seconds between the repeats of the FDT, and half the validity of an FDT Instance. See fdt_repeat_interval().
      unsigned _fdt_repeat_interval = 5;
      uint16_t _toi = 1;

      uint32_t _max_payload;
      FecOti _fec_oti;

      completion_callback_t _completion_cb = nullptr;
      std::string _mcast_address;

      uint32_t _rate_limit = 0;
      std::optional<boost::asio::ip::udp::endpoint> _tunnel_endpoint = std::nullopt;
      boost::asio::ip::address _tunnel_local_address;
      // Guards the socket and the tunnel endpoint it follows, which udp_tunnel_address() changes together while the io_context sends, and the
      // marking of the socket. Nothing is taken while holding it, and it is not held across a wait.
      std::mutex _socket_mutex;

      std::atomic<bool> _active;
      // FEC redundancy level applied to content objects of this session, as a
      // percentage of a source block's k symbols. See kDefaultFecRedundancyLevel.
      uint32_t _fec_redundancy_level;
      std::atomic<bool> _deactivate_when_all_files_sent = false;
      // The octet set by traffic_class(), already masked with 0xFC. Read by the thread that sends the packets.
      std::atomic<uint8_t> _traffic_class{0};
  };

} // end namespace LibFlute
