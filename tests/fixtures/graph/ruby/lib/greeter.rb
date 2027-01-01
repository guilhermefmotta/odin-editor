require_relative 'util'

module Shop
  class Greeter < Base
    def greet(name)
      Util.clean(name).capitalize
    end

    def valid?(name)
      !name.empty?
    end
  end
end
