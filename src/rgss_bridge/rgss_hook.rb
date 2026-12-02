# encoding: utf-8
# Copyright 2026 anonGameTools contributors
# SPDX-License-Identifier: Apache-2.0
# Ruby 1.8.1 (RGSS1/RGSS2) and Ruby 1.9.2 (RGSS3) compatible live translation hook.
# Evaluated strictly once on the game's main thread via RGSSEval.
# IMPORTANT: RGSSEval runs inside the active Ruby frame (e.g. Scene_Base#update),
# so all top-level classes/modules MUST be referenced via :: and patched via class_eval.

unless defined?($__agt_rgss_hooked) && $__agt_rgss_hooked
  $__agt_rgss_in_hook = false

  module ::AgtRgssBridge
    @ready = false
    @api_en = nil
    @api_lu = nil
    @api_pv = nil
    @buf_cap = 8192
    @buf = "\0" * 8192
    @buf.force_encoding('ASCII-8BIT') if @buf.respond_to?(:force_encoding)
    @last_poll_frame = nil
    @last_poll_ver = 0

    dll_path = __AGT_RGSS_DLL_PATH__
    unless defined?(::Win32API)
      begin
        require 'Win32API'
      rescue ::Exception
      end
    end
    raise 'Win32API unavailable' unless defined?(::Win32API)
    begin
      @api_en = ::Win32API.new(dll_path, 'agt_rgss_is_enabled', [], 'i')
      @api_lu = ::Win32API.new(dll_path, 'agt_rgss_lookup', %w(p i p i), 'i')
      @api_pv = ::Win32API.new(dll_path, 'agt_rgss_poll_version', [], 'i')
      @api_en.call
      @ready = true
    rescue ::Exception
      @api_en = ::Win32API.new('rgss_bridge_x86.dll', 'agt_rgss_is_enabled', [], 'i')
      @api_lu = ::Win32API.new('rgss_bridge_x86.dll', 'agt_rgss_lookup', %w(p i p i), 'i')
      @api_pv = ::Win32API.new('rgss_bridge_x86.dll', 'agt_rgss_poll_version', [], 'i')
      @api_en.call
      @ready = true
    end

    def self.ready?
      @ready
    end

    def self.enabled?
      return false unless @ready && @api_en
      begin
        @api_en.call != 0
      rescue ::Exception
        false
      end
    end

    def self.poll_version
      return 0 unless @ready && @api_pv
      begin
        @api_pv.call
      rescue ::Exception
        0
      end
    end

    def self.cached_poll_version
      return 0 unless @ready && @api_pv
      if defined?(::Graphics) && ::Graphics.respond_to?(:frame_count)
        fc = ::Graphics.frame_count
        return @last_poll_ver if @last_poll_frame == fc
        @last_poll_frame = fc
      end
      @last_poll_ver = poll_version
    end

    def self.tr(str)
      return str unless @ready && @api_lu
      return str if $__agt_rgss_in_hook
      return str unless str.is_a?(::String)
      return str if str.empty?
      begin
        src = str
        if src.respond_to?(:encoding)
          enc_name = src.encoding.name
          if enc_name != 'UTF-8' && enc_name != 'ASCII-8BIT' && enc_name != 'US-ASCII'
            begin
              src = src.encode('UTF-8')
            rescue ::Exception
              src = str
            end
          end
        end
        len = src.respond_to?(:bytesize) ? src.bytesize : src.size
        return str if len <= 0 || len > 2048
        $__agt_rgss_in_hook = true
        begin
          n = @api_lu.call(src, len, @buf, @buf_cap)
          if n > 0 && n <= @buf_cap
            out = @buf[0, n]
            out.force_encoding('UTF-8') if out.respond_to?(:force_encoding)
            return out
          end
        ensure
          $__agt_rgss_in_hook = false
        end
      rescue ::Exception
        $__agt_rgss_in_hook = false
      end
      str
    end
  end

  if ::AgtRgssBridge.ready?
    if defined?(::Game_Message) && ::Game_Message.method_defined?(:add) && !::Game_Message.method_defined?(:__agt_orig_add)
      ::Game_Message.class_eval do
        alias_method :__agt_orig_add, :add
        def add(text)
          text = ::AgtRgssBridge.tr(text) if text.is_a?(::String)
          __agt_orig_add(text)
        end
      end
    end

    if defined?(::Window_Base) && ::Window_Base.method_defined?(:convert_escape_characters) && !::Window_Base.method_defined?(:__agt_orig_convert_escape_characters)
      ::Window_Base.class_eval do
        alias_method :__agt_orig_convert_escape_characters, :convert_escape_characters
        def convert_escape_characters(text)
          skip_msg = defined?(::Window_Message) && is_a?(::Window_Message) && defined?(::Game_Message) && ::Game_Message.method_defined?(:__agt_orig_add)
          text = ::AgtRgssBridge.tr(text) if !skip_msg && text.is_a?(::String)
          __agt_orig_convert_escape_characters(text)
        end
      end
    end

    if defined?(::Window_Base) && ::Window_Base.method_defined?(:process_normal_character) && !::Window_Base.method_defined?(:__agt_orig_process_normal_character)
      ::Window_Base.class_eval do
        alias_method :__agt_orig_process_normal_character, :process_normal_character
        def process_normal_character(c, pos)
          prev = $__agt_rgss_in_hook
          $__agt_rgss_in_hook = true
          begin
            __agt_orig_process_normal_character(c, pos)
          ensure
            $__agt_rgss_in_hook = prev
          end
        end
      end
    end

    if defined?(::Bitmap) && ::Bitmap.method_defined?(:draw_text) && !::Bitmap.method_defined?(:__agt_orig_draw_text)
      ::Bitmap.class_eval do
        alias_method :__agt_orig_draw_text, :draw_text
        def draw_text(*args)
          if args.size >= 5 && args[4].is_a?(::String)
            args[4] = ::AgtRgssBridge.tr(args[4])
          elsif args.size >= 2 && args[1].is_a?(::String)
            args[1] = ::AgtRgssBridge.tr(args[1])
          end
          __agt_orig_draw_text(*args)
        end
      end
    end

    if defined?(::Window_Command) && ::Window_Command.method_defined?(:update) && ::Window_Command.method_defined?(:refresh) && !::Window_Command.method_defined?(:__agt_orig_update)
      ::Window_Command.class_eval do
        alias_method :__agt_orig_update, :update
        def update
          __agt_orig_update
          ver = ::AgtRgssBridge.cached_poll_version
          if @__agt_poll_ver.nil? && (ver & 1) == 0
            @__agt_poll_ver = ver
          elsif @__agt_poll_ver != ver
            @__agt_poll_ver = ver
            begin
              refresh
            rescue ::Exception
            end
          end
        end
      end
    end

    $__agt_rgss_hooked = true

    if defined?(::ObjectSpace) && defined?(::Window_Base)
      ::ObjectSpace.each_object(::Window_Base) do |w|
        begin
          if w && (!w.respond_to?(:disposed?) || !w.disposed?) && w.respond_to?(:refresh)
            w.refresh
          end
        rescue ::Exception
        end
      end
    end

    # Pre-warm core UI command strings from $data_system so menus translate on frame 1 with 0ms cache hits
    if ::AgtRgssBridge.enabled? && defined?($data_system) && $data_system
      begin
        if $data_system.respond_to?(:game_title) && $data_system.game_title.is_a?(::String)
          ::AgtRgssBridge.tr($data_system.game_title)
        end
        if $data_system.respond_to?(:terms) && $data_system.terms && $data_system.terms.respond_to?(:commands) && $data_system.terms.commands.is_a?(::Array)
          $data_system.terms.commands.each do |cmd|
            ::AgtRgssBridge.tr(cmd) if cmd.is_a?(::String) && !cmd.empty?
          end
        end
      rescue ::Exception
      end
    end
  end
end
